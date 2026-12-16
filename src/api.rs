use crate::Result;
use std::fmt::Write;

pub struct Request {
    pub method: &'static str,
    pub body: String,
}

fn encode(value: &str) -> String {
    let mut out = String::new();
    for byte in value.bytes() {
        if byte.is_ascii_alphanumeric() || b"-._~".contains(&byte) {
            out.push(byte as char);
        } else {
            write!(out, "%{byte:02X}").expect("writing to String");
        }
    }
    out
}

pub fn parse(args: &[&str]) -> Result<Request> {
    let (method, keys): (_, &[&str]) = match args {
        ["me"] => ("getMe", &[]),
        ["commands"] => ("getMyCommands", &[]),
        ["webhook"] => ("getWebhookInfo", &[]),
        ["updates"] => ("getUpdates", &[]),
        ["updates", _] => ("getUpdates", &["offset"]),
        ["chat", _] => ("getChat", &["chat_id"]),
        ["members", _] => ("getChatMemberCount", &["chat_id"]),
        ["send", _, _] => ("sendMessage", &["chat_id", "text"]),
        ["photo", _, _] => ("sendPhoto", &["chat_id", "photo"]),
        ["edit", _, _, _] => ("editMessageText", &["chat_id", "message_id", "text"]),
        ["delete", _, _] => ("deleteMessage", &["chat_id", "message_id"]),
        ["forward", _, _, _] => ("forwardMessage", &["chat_id", "from_chat_id", "message_id"]),
        _ => return Err("invalid arguments; see teleforge help".into()),
    };
    let mut fields = Vec::new();
    for (&key, &value) in keys.iter().zip(&args[1..]) {
        if value.trim().is_empty() {
            return Err("empty argument".into());
        }
        match key {
            "offset" => {
                value.parse::<u32>()?;
            }
            "message_id" => {
                value.parse::<std::num::NonZeroU32>()?;
            }
            "photo" if !value.starts_with("https://") => {
                return Err("expected HTTPS photo URL".into())
            }
            _ => {}
        }
        fields.push(format!("{key}={}", encode(value)));
    }
    Ok(Request {
        method,
        body: fields.join("&"),
    })
}

#[test]
fn form() {
    let r = parse(&["send", "-42", "a&+ ☀"]).unwrap();
    assert_eq!(r.body, "chat_id=-42&text=a%26%2B%20%E2%98%80");
    assert!(parse(&["updates", "-1"]).is_err());
    assert!(parse(&["delete", "42", "0"]).is_err());
}
