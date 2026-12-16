mod account;
mod api;
mod desktop;
mod inbox;
mod sdl;
mod transport;

use std::{env, error::Error, process::ExitCode};
type Result<T> = std::result::Result<T, Box<dyn Error>>;
const HELP: &str = "Teleforge Desktop 0.1.0 — Telegram personal accounts, bot inbox and notebooks
Usage: teleforge [COMMAND]
  gui                         desktop, local notebooks (default)
  gui --account               personal Telegram session (TELEGRAM_API_ID / TELEGRAM_API_HASH)
  gui --bot                   Telegram bot inbox and replies
  gui --smoke                 render one frame then exit
  check                       offline transport and JSON check
  me | commands | webhook     inspect bot configuration
  updates [OFFSET]            read pending updates (higher offsets acknowledge earlier ones)
  chat CHAT | members CHAT    inspect a chat or count members
  send CHAT TEXT              send text
  edit CHAT MESSAGE_ID TEXT   change a bot message
  delete CHAT MESSAGE_ID      remove a message
  forward TO FROM MESSAGE_ID  forward a message
  photo CHAT HTTPS_URL        send a public photo
Bot commands require TELEGRAM_BOT_TOKEN. CLI API results are JSON.";

fn run() -> Result<()> {
    let args: Vec<_> = env::args_os()
        .skip(1)
        .map(|s| s.into_string().map_err(|_| "expected UTF-8 arguments"))
        .collect::<std::result::Result<_, _>>()?;
    let words: Vec<_> = args.iter().map(String::as_str).collect();
    match words.as_slice() {
        [] | ["gui"] => desktop::run(false, false)?,
        ["gui", "--account"] => desktop::start(false, false, true)?,
        ["gui", "--bot"] => desktop::run(true, false)?,
        ["gui", "--smoke"] => desktop::run(false, true)?,
        ["help" | "-h" | "--help"] => println!("{HELP}"),
        ["check"] => {
            transport::check()?;
            account::check()?;
            println!("OK: TDLib, HTTPS and Rust JSON ready (offline)");
        }
        command => {
            let request = api::parse(command)?;
            let token = env::var("TELEGRAM_BOT_TOKEN").map_err(|_| "set TELEGRAM_BOT_TOKEN")?;
            let response = transport::post(&token, request)?;
            print!("{}", transport::decode(&response)?);
        }
    }
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("teleforge: {e}");
            ExitCode::FAILURE
        }
    }
}
