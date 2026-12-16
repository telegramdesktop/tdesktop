//! TDLib owns authorization, MTProto and the local database. Only consume
//! authorization states emitted by TDLib; an `ok` response is not a login.
use crate::{
    inbox::{self, Chat},
    Result,
};
use json::{object, JsonValue as Value};
use std::{
    collections::{BTreeMap, HashMap},
    env, fs,
    os::unix::fs::{DirBuilderExt, PermissionsExt},
};
use teleforge_tdjson::Client;

#[derive(Debug, PartialEq, Eq, Clone, Copy)]
pub enum Stage {
    Starting,
    Phone,
    Code,
    Email,
    EmailCode,
    Password,
    Ready,
    Confirm,
    Closing,
    Closed,
    Unsupported,
}
impl Stage {
    pub fn prompt(self) -> &'static str {
        match self {
            Self::Starting => "Opening your Telegram session…",
            Self::Phone => "Phone number with country code, e.g. +49…",
            Self::Code => "Enter the login code sent by Telegram",
            Self::Email => "Telegram requires your email address",
            Self::EmailCode => "Enter the code sent to your email",
            Self::Password => "Enter your Telegram two-step verification password",
            Self::Confirm => "Log out and remove this device’s Telegram session?",
            Self::Closing => "Closing your Telegram session…",
            Self::Closed => "Session closed. Restart Teleforge to sign in again.",
            Self::Unsupported => "This authorization method is not supported.",
            Self::Ready => "Signed in",
        }
    }
    pub fn input(self) -> bool {
        matches!(
            self,
            Self::Phone | Self::Code | Self::Email | Self::EmailCode | Self::Password
        )
    }
    fn request(self, value: &str) -> Result<Value> {
        let text = value.trim();
        Ok(match self {
            Self::Phone => {
                let digits = text
                    .strip_prefix('+')
                    .ok_or("Use international format starting with +")?;
                if !(5..=15).contains(&digits.len()) || !digits.bytes().all(|b| b.is_ascii_digit())
                {
                    return Err("Enter the country code and digits only".into());
                }
                object! {"@type":"setAuthenticationPhoneNumber",phone_number:text}
            }
            Self::Code => object! {"@type":"checkAuthenticationCode",code:text},
            Self::Email => object! {"@type":"setAuthenticationEmailAddress",email_address:text},
            Self::EmailCode => {
                object! {"@type":"checkAuthenticationEmailCode",code:{"@type":"emailAddressAuthenticationCode",code:text}}
            }
            Self::Password => object! {"@type":"checkAuthenticationPassword",password:value},
            Self::Confirm => object! {"@type":"logOut"},
            _ => return Err("No input expected".into()),
        })
    }
}
fn kind(v: &Value) -> &str {
    v["@type"].as_str().unwrap_or("")
}
fn clean(s: &str) -> String {
    s.chars()
        .take(4096)
        .map(|c| if c.is_control() { ' ' } else { c })
        .collect()
}
fn parameters() -> Result<Value> {
    let id = env::var("TELEGRAM_API_ID")
        .ok()
        .and_then(|s| s.parse::<i32>().ok())
        .filter(|v| *v > 0)
        .ok_or("Set TELEGRAM_API_ID and TELEGRAM_API_HASH from my.telegram.org/apps")?;
    let hash = env::var("TELEGRAM_API_HASH")
        .map_err(|_| "Set TELEGRAM_API_HASH from my.telegram.org/apps")?;
    if hash.len() != 32 || !hash.bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err("Expected 32 hex digits in TELEGRAM_API_HASH".into());
    }
    let dir = inbox::directory()?.join("session");
    if !dir.is_absolute() {
        return Err("XDG_DATA_HOME must be absolute".into());
    }
    fs::DirBuilder::new()
        .recursive(true)
        .mode(0o700)
        .create(&dir)?;
    if !fs::symlink_metadata(&dir)?.is_dir() {
        return Err("Invalid session directory".into());
    }
    fs::set_permissions(&dir, fs::Permissions::from_mode(0o700))?;
    let path = dir.to_str().ok_or("Expected UTF-8 data directory")?;
    Ok(
        object! {"@type":"setTdlibParameters",database_directory:path,files_directory:path,use_file_database:true,use_chat_info_database:true,use_message_database:true,use_secret_chats:false,api_id:id,api_hash:hash,system_language_code:"en",device_model:"Teleforge Desktop",system_version:"Linux",application_version:env!("CARGO_PKG_VERSION")},
    )
}
#[derive(Default)]
struct Timeline(BTreeMap<i64, (bool, String)>);
impl Timeline {
    fn insert(&mut self, m: &Value) {
        let Some(id) = m["id"].as_i64() else { return };
        let content = &m["content"];
        let text = content["text"]["text"]
            .as_str()
            .or(content["caption"]["text"].as_str())
            .filter(|s| !s.trim().is_empty())
            .unwrap_or("[Media or service message]");
        let mut text = clean(text);
        if !m["sending_state"].is_null() {
            text.push_str(
                if kind(&m["sending_state"]) == "messageSendingStateFailed" {
                    " • Failed"
                } else {
                    " • Pending"
                },
            )
        }
        self.0.insert(id, (m["is_outgoing"] == true, text));
        while self.0.len() > 100 {
            self.0.pop_first();
        }
    }
}
pub struct Account {
    client: Client,
    params: Option<Value>,
    pub stage: Stage,
    pub field: String,
    pub status: String,
    pub waiting: bool,
    titles: HashMap<i64, String>,
    history: HashMap<i64, Timeline>,
    pub pending: Option<(i64, String)>,
}
impl Account {
    pub fn open() -> Result<Self> {
        let params = parameters()?;
        let mut client = Client::open().ok_or("TDLib initialization failed")?;
        client.send(r#"{"@type":"getAuthorizationState"}"#)?;
        Ok(Self {
            client,
            params: Some(params),
            stage: Stage::Starting,
            field: String::new(),
            status: "Telegram • Starting TDLib".into(),
            waiting: false,
            titles: HashMap::new(),
            history: HashMap::new(),
            pending: None,
        })
    }
    fn send(&mut self, mut v: Value, tag: &str) -> Result<()> {
        v["@extra"] = tag.into();
        self.client.send(&v.dump())?;
        Ok(())
    }
    pub fn submit(&mut self) -> Result<()> {
        if self.waiting || (!self.stage.input() && self.stage != Stage::Confirm) {
            return Ok(());
        }
        if self.stage.input() && self.field.is_empty() {
            return Ok(());
        }
        let value = std::mem::take(&mut self.field);
        let request = self.stage.request(&value)?;
        self.send(request, "auth")?;
        self.waiting = true;
        self.status = "Waiting for Telegram…".into();
        Ok(())
    }
    pub fn load(&mut self, id: i64) -> Result<()> {
        self.send(object!{"@type":"getChatHistory",chat_id:id,limit:50,from_message_id:0,offset:0,only_local:false},"history")
    }
    pub fn reply(&mut self, id: i64, text: String) -> Result<()> {
        if self.pending.is_none() {
            self.send(object!{"@type":"sendMessage",chat_id:id,input_message_content:{"@type":"inputMessageText",text:{"@type":"formattedText",text:text.as_str()}}},"send")?;
            self.pending = Some((id, text));
            self.status = "Telegram • Submitting message…".into();
        }
        Ok(())
    }
    fn authorization(&mut self, state: &Value) -> Result<()> {
        self.waiting = false;
        self.field = String::new();
        self.status = "Telegram • Sign in".into();
        self.stage = match kind(state) {
            "authorizationStateWaitTdlibParameters" => {
                if let Some(params) = self.params.take() {
                    self.send(params, "params")?;
                }
                Stage::Starting
            }
            "authorizationStateWaitPhoneNumber" => Stage::Phone,
            "authorizationStateWaitCode" => Stage::Code,
            "authorizationStateWaitPassword" => Stage::Password,
            "authorizationStateWaitEmailAddress" => Stage::Email,
            "authorizationStateWaitEmailCode" => Stage::EmailCode,
            "authorizationStateReady" => {
                self.status = "Telegram • Signed in".into();
                self.send(object! {"@type":"loadChats",limit:80}, "load")?;
                Stage::Ready
            }
            "authorizationStateLoggingOut" | "authorizationStateClosing" => {
                self.status = "Telegram • Closing".into();
                Stage::Closing
            }
            "authorizationStateClosed" => {
                self.status = "Telegram • Disconnected".into();
                Stage::Closed
            }
            _ => Stage::Unsupported,
        };
        Ok(())
    }
    fn message(
        &mut self,
        m: &Value,
        old: Option<i64>,
        chats: &mut [Chat],
        active: usize,
        live: bool,
    ) {
        let Some(id) = m["chat_id"].as_i64() else {
            return;
        };
        let timeline = self.history.entry(id).or_default();
        if let Some(key) = old {
            timeline.0.remove(&key);
        }
        timeline.insert(m);
        if let Some((i, c)) = chats.iter_mut().enumerate().find(|(_, c)| c.id == id) {
            c.lines = timeline.0.values().cloned().collect();
            if live && i != active && m["is_outgoing"] != true {
                c.unread += 1;
            }
        }
    }
    pub fn poll(&mut self, chats: &mut Vec<Chat>, active: usize) -> Result<bool> {
        let mut dirty = false;
        for _ in 0..128 {
            let Some(raw) = self.client.receive(0.0) else {
                break;
            };
            let v = json::parse(&raw)?;
            let tag = v["@extra"].as_str().unwrap_or("");
            match kind(&v) {
                "updateAuthorizationState" => self.authorization(&v["authorization_state"])?,
                "updateConnectionState" if self.stage == Stage::Ready => {
                    self.status = match kind(&v["state"]) {
                        "connectionStateReady" => "Telegram • Connected",
                        "connectionStateWaitingForNetwork" => "Telegram • Offline",
                        _ => "Telegram • Connecting…",
                    }
                    .into()
                }
                "ok" | "error" if tag == "load" => {
                    self.send(object! {"@type":"getChats",limit:80}, "list")?
                }
                "error" => {
                    if tag == "auth" {
                        self.waiting = false;
                    }
                    if tag == "send" {
                        self.pending = None;
                    }
                    if tag == "params" {
                        self.stage = Stage::Unsupported;
                    }
                    self.status = format!(
                        "Telegram {}: {}",
                        v["code"],
                        clean(v["message"].as_str().unwrap_or("Request failed"))
                            .chars()
                            .take(120)
                            .collect::<String>()
                    );
                }
                "updateNewChat" | "updateChatTitle" => {
                    let c = if v.has_key("chat") { &v["chat"] } else { &v };
                    if let Some(id) = c["id"].as_i64().or(c["chat_id"].as_i64()) {
                        let name = clean(c["title"].as_str().unwrap_or("Chat"));
                        self.titles.insert(id, name.clone());
                        if let Some(chat) = chats.iter_mut().find(|c| c.id == id) {
                            chat.title = name;
                        }
                    }
                }
                "chats" => {
                    for id in v["chat_ids"].members().filter_map(Value::as_i64) {
                        if !chats.iter().any(|c| c.id == id) {
                            chats.push(Chat {
                                id,
                                title: self
                                    .titles
                                    .get(&id)
                                    .cloned()
                                    .unwrap_or_else(|| id.to_string()),
                                ..Default::default()
                            });
                        }
                    }
                    if let Some(c) = chats.get(active) {
                        self.load(c.id)?;
                    }
                }
                "messages" => {
                    for m in v["messages"].members() {
                        self.message(m, None, chats, active, false)
                    }
                }
                "message" if tag == "send" => {
                    if let Some((id, text)) = self.pending.take() {
                        if let Some(c) = chats
                            .iter_mut()
                            .find(|c| c.id == id && c.draft.trim() == text)
                        {
                            c.draft.clear();
                        }
                    }
                    self.message(&v, None, chats, active, false);
                    self.status = "Telegram • Submitted".into();
                }
                "updateNewMessage" | "updateMessageSendSucceeded" | "updateMessageSendFailed" => {
                    let m = &v["message"];
                    if let Some(id) = m["chat_id"].as_i64() {
                        if !chats.iter().any(|c| c.id == id) {
                            chats.push(Chat {
                                id,
                                title: self
                                    .titles
                                    .get(&id)
                                    .cloned()
                                    .unwrap_or_else(|| id.to_string()),
                                ..Default::default()
                            });
                        }
                    }
                    self.message(
                        m,
                        v["old_message_id"].as_i64(),
                        chats,
                        active,
                        kind(&v) == "updateNewMessage",
                    );
                    match kind(&v) {
                        "updateMessageSendFailed" => {
                            self.status = "Telegram • Message failed".into()
                        }
                        "updateMessageSendSucceeded" => self.status = "Telegram • Sent".into(),
                        _ => {}
                    }
                }
                "updateDeleteMessages" if v["from_cache"] != true => {
                    if let Some(id) = v["chat_id"].as_i64() {
                        if let Some(t) = self.history.get_mut(&id) {
                            for key in v["message_ids"].members().filter_map(Value::as_i64) {
                                t.0.remove(&key);
                            }
                            if let Some(c) = chats.iter_mut().find(|c| c.id == id) {
                                c.lines = t.0.values().cloned().collect();
                            }
                        }
                    }
                }
                _ => continue,
            }
            dirty = true;
        }
        Ok(dirty)
    }
}
impl Drop for Account {
    fn drop(&mut self) {
        if self.stage == Stage::Closed {
            return;
        }
        // Closing preserves authorization. Only an explicit, confirmed logOut revokes it.
        if self.stage != Stage::Closing && !(self.stage == Stage::Confirm && self.waiting) {
            let _ = self.client.send(r#"{"@type":"close"}"#);
        }
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
        while std::time::Instant::now() < deadline {
            if let Some(raw) = self.client.receive(0.05) {
                if let Ok(v) = json::parse(&raw) {
                    if kind(&v["authorization_state"]) == "authorizationStateClosed" {
                        break;
                    }
                }
            }
        }
    }
}
pub fn check() -> Result<()> {
    let mut client = Client::open().ok_or("TDLib initialization failed")?;
    client.send(r#"{"@type":"getAuthorizationState"}"#)?;
    for _ in 0..20 {
        if let Some(data) = client.receive(0.1) {
            let v = json::parse(&data)?;
            if kind(&v) == "authorizationStateWaitTdlibParameters"
                || kind(&v["authorization_state"]) == "authorizationStateWaitTdlibParameters"
            {
                return Ok(());
            }
        }
    }
    Err("TDLib did not report its initial authorization state".into())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn initial_state() {
        check().unwrap()
    }
    #[test]
    fn requests() {
        assert!(Stage::Phone.request("123").is_err());
        assert_eq!(Stage::Password.request(" a ").unwrap()["password"], " a ");
        assert_eq!(Stage::Code.request("00123").unwrap()["code"], "00123");
    }
    #[test]
    fn logout_is_explicit() {
        assert_eq!(kind(&Stage::Confirm.request("").unwrap()), "logOut");
        assert!(Stage::Ready.request("").is_err());
    }
    #[test]
    fn dedup() {
        let mut t = Timeline::default();
        let m = object! {id:7,content:{text:{text:"hello"}}};
        t.insert(&m);
        t.insert(&m);
        assert_eq!(t.0.len(), 1);
    }
}

#[test]
#[ignore = "run with an isolated XDG_DATA_HOME and dummy app parameters"]
fn phone_prompt() {
    let dir = std::env::temp_dir().join(format!("teleforge-tdtest-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    std::env::set_var("XDG_DATA_HOME", &dir);
    std::env::set_var("TELEGRAM_API_ID", "1");
    std::env::set_var("TELEGRAM_API_HASH", "0".repeat(32));
    let mut session = Account::open().unwrap();
    let mut chats = Vec::new();
    for _ in 0..200 {
        session.poll(&mut chats, 0).unwrap();
        if session.stage != Stage::Starting {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(10));
    }
    assert_eq!(session.stage, Stage::Phone, "{}", session.status);
    assert_eq!(
        fs::metadata(dir.join("teleforge/session"))
            .unwrap()
            .permissions()
            .mode()
            & 0o777,
        0o700
    );
    session.field = "test".into();
    session
        .authorization(&object! {"@type":"authorizationStateWaitCode"})
        .unwrap();
    assert!(session.field.is_empty());
    assert_eq!(session.stage, Stage::Code);
    session
        .authorization(&object! {"@type":"authorizationStateWaitPassword"})
        .unwrap();
    assert_eq!(session.stage, Stage::Password);
    drop(session);
    std::fs::remove_dir_all(dir).unwrap();
}
