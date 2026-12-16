use crate::{api, transport, Result};
use std::{
    env,
    fs::{self, OpenOptions},
    io::Write,
    os::unix::fs::OpenOptionsExt,
    path::PathBuf,
};
#[derive(Default)]
pub struct Chat {
    pub id: i64,
    pub title: String,
    pub lines: Vec<(bool, String)>,
    pub draft: String,
    pub unread: usize,
}
pub fn directory() -> Result<PathBuf> {
    let dir = match env::var_os("XDG_DATA_HOME").filter(|p| !p.is_empty()) {
        Some(p) => PathBuf::from(p),
        None => PathBuf::from(env::var_os("HOME").ok_or("HOME is unset")?).join(".local/share"),
    };
    Ok(dir.join("teleforge"))
}
fn path(id: i64) -> Result<PathBuf> {
    Ok(directory()?.join(format!("{id}.txt")))
}
pub fn local() -> Result<Vec<Chat>> {
    ["Saved Messages", "Ideas", "Tasks"]
        .into_iter()
        .enumerate()
        .map(|(i, name)| {
            let id = i as i64;
            let data = match fs::read_to_string(path(id)?) {
                Ok(data) => data,
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
                Err(e) => return Err(e.into()),
            };
            Ok(Chat {
                id,
                title: name.into(),
                lines: data
                    .lines()
                    .filter(|s| !s.trim().is_empty())
                    .map(|s| (true, s.into()))
                    .collect(),
                ..Default::default()
            })
        })
        .collect()
}
pub fn save(id: i64, text: &str) -> Result<()> {
    let file = path(id)?;
    fs::create_dir_all(file.parent().ok_or("missing data directory")?)?;
    writeln!(
        OpenOptions::new()
            .create(true)
            .append(true)
            .mode(0o600)
            .open(file)?,
        "{text}"
    )?;
    Ok(())
}

pub struct Incoming {
    pub update: u64,
    pub chat: i64,
    pub title: String,
    pub text: String,
}
fn messages(json: &str) -> Result<Vec<Incoming>> {
    let data = json::parse(json)?;
    if !data.is_array() {
        return Err("invalid updates".into());
    }
    let clean = |s: &str| {
        s.chars()
            .map(|c| if c.is_control() { ' ' } else { c })
            .collect::<String>()
    };
    let mut rows = Vec::new();
    for item in data.members() {
        let msg = if item.has_key("message") {
            &item["message"]
        } else {
            &item["channel_post"]
        };
        if msg.is_null() {
            continue;
        }
        let chat = &msg["chat"];
        let id = chat["id"].as_i64().ok_or("missing chat id")?;
        let title = ["title", "first_name", "username"]
            .iter()
            .find_map(|k| chat[*k].as_str())
            .map(clean)
            .unwrap_or_else(|| id.to_string());
        let mut text = clean(
            msg["text"]
                .as_str()
                .or(msg["caption"].as_str())
                .unwrap_or("[Media or service message]"),
        );
        if chat["type"] != "private" {
            text = format!(
                "{}: {text}",
                clean(msg["from"]["first_name"].as_str().unwrap_or("Channel"))
            );
        }
        rows.push(Incoming {
            update: item["update_id"].as_u64().ok_or("missing update id")?,
            chat: id,
            title,
            text,
        });
    }
    Ok(rows)
}
pub enum Task {
    Refresh,
    Send(i64, String),
}
pub enum Reply {
    Inbox(Vec<Incoming>),
    Sent(i64, String),
}
pub fn execute(task: Task) -> Result<Reply> {
    let token = env::var("TELEGRAM_BOT_TOKEN")?;
    let call = |args: &[&str]| transport::decode(&transport::post(&token, api::parse(args)?)?);
    match task {
        Task::Refresh => Ok(Reply::Inbox(messages(&call(&["updates"])?)?)),
        Task::Send(id, text) => {
            call(&["send", &id.to_string(), &text])?;
            Ok(Reply::Sent(id, text))
        }
    }
}
#[test]
fn parse_updates() {
    let rows=messages(r#"[{"update_id":123,"message":{"chat":{"id":-1234567890123,"title":"Dev","type":"group"},"from":{"first_name":"Ada"},"text":"Hello\nRust\t✓"}},{"update_id":124,"poll":{}}]"#).unwrap();
    assert_eq!(rows.len(), 1);
    assert_eq!(rows[0].chat, -1234567890123);
    assert_eq!(rows[0].text, "Ada: Hello Rust ✓");
}
