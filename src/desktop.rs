use crate::account::{Account, Stage};
use crate::{
    inbox::{self, Chat, Reply, Task},
    sdl::{Event, Rect, Window},
    Result,
};
use std::{collections::HashSet, env, sync::mpsc, thread};
const SIDE: i32 = 240;
const WHITE: u32 = 0xf2f6fb;
const MUTED: u32 = 0x9baec5;
const ORANGE: u32 = 0xff824f;
const PANEL: u32 = 0x192434;
struct App {
    chats: Vec<Chat>,
    active: usize,
    first: usize,
    scroll: i32,
    limit: i32,
    seen: HashSet<u64>,
    bot: bool,
    personal: bool,
    busy: bool,
    status: String,
}
impl App {
    fn accept(&mut self, reply: Reply) {
        match reply {
            Reply::Inbox(rows) => {
                for row in rows {
                    if !self.seen.insert(row.update) {
                        continue;
                    }
                    let i = self
                        .chats
                        .iter()
                        .position(|c| c.id == row.chat)
                        .unwrap_or_else(|| {
                            self.chats.push(Chat {
                                id: row.chat,
                                title: row.title,
                                ..Default::default()
                            });
                            self.chats.len() - 1
                        });
                    let c = &mut self.chats[i];
                    c.lines.push((false, row.text));
                    if i != self.active {
                        c.unread += 1;
                    }
                }
                self.status = "Telegram bot • Pending updates loaded".into();
            }
            Reply::Sent(id, text) => {
                if let Some(c) = self.chats.iter_mut().find(|c| c.id == id) {
                    if c.draft.trim() == text {
                        c.draft.clear()
                    }
                    c.lines.push((true, text));
                }
                self.status = "Telegram bot • Sent".into();
                self.scroll = 0;
            }
        }
    }
    fn render(&mut self, ui: &Window) -> Result<()> {
        let (w, h) = ui.size();
        if w < 680 || h < 400 {
            return Ok(());
        }
        ui.fill(Rect(0, 0, w, h), 0x101823);
        ui.fill(Rect(0, 0, SIDE, h), PANEL);
        ui.fill(Rect(SIDE + 1, 0, w - SIDE, 74), PANEL);
        ui.text(20, 22, "Teleforge", 2, ORANGE)?;
        ui.text(
            158,
            26,
            if self.personal {
                "Log out"
            } else if self.bot {
                "Refresh"
            } else {
                "Sign in"
            },
            0,
            WHITE,
        )?;
        ui.clip(Some(Rect(0, 74, SIDE, h - 108)));
        for (i, c) in self.chats.iter().enumerate().skip(self.first) {
            let y = 74 + (i - self.first) as i32 * 76;
            if y >= h - 34 {
                break;
            }
            if i == self.active {
                ui.fill(Rect(0, y, SIDE, 76), 0x2e425b);
                ui.fill(Rect(0, y, 4, 76), ORANGE)
            }
            ui.fill(
                Rect(15, y + 17, 40, 40),
                [0x336eb0, 0x7756a8, 0x267b74][i % 3],
            );
            ui.text(
                27,
                y + 24,
                &c.title.chars().take(1).collect::<String>(),
                2,
                WHITE,
            )?;
            ui.clip(Some(Rect(66, y, 143, 76)));
            ui.text(66, y + 14, &c.title, 1, WHITE)?;
            let preview = c.lines.last().map_or("No messages".to_owned(), |(_, s)| {
                s.chars().take(24).collect()
            });
            ui.text(66, y + 40, &preview, 0, MUTED)?;
            ui.clip(Some(Rect(0, 74, SIDE, h - 108)));
            if c.unread > 0 {
                ui.text(212, y + 15, &c.unread.to_string(), 0, ORANGE)?;
            }
        }
        ui.clip(None);
        if let Some(c) = self.chats.get(self.active) {
            ui.text(SIDE + 22, 10, &c.title, 2, WHITE)?;
            let sub = if self.personal {
                format!("Personal Telegram   /   Chat {}", c.id)
            } else if self.bot {
                format!("Telegram bot   /   Chat {}", c.id)
            } else {
                "Private notebook   /   This device only".into()
            };
            ui.text(SIDE + 22, 42, &sub, 0, MUTED)?;
            ui.clip(Some(Rect(SIDE, 74, w - SIDE, h - 184)));
            let mut bottom = h - 130 + self.scroll;
            if c.lines.is_empty() && !self.personal {
                ui.text(
                    SIDE + 24,
                    105,
                    "Write a note below to save it on this device.",
                    1,
                    MUTED,
                )?;
            }
            for (mine, line) in c.lines.iter().rev() {
                // Bound texture dimensions even on long unbroken UTF-8 messages.
                let chars: Vec<char> = line.chars().collect();
                for part in chars.chunks(512).rev() {
                    let s = part.iter().collect::<String>();
                    if s.trim().is_empty() {
                        continue;
                    }
                    let t = ui.label(&s, 1, WHITE, ((w - SIDE) * 7 / 10) as u32)?;
                    let x = if *mine { w - t.w - 48 } else { SIDE + 20 };
                    bottom -= t.h + 24;
                    ui.fill(
                        Rect(x, bottom, t.w + 28, t.h + 24),
                        if *mine { 0x285d92 } else { 0x253449 },
                    );
                    t.draw(x + 14, bottom + 12)?;
                    bottom -= 12;
                }
                if bottom <= 74 {
                    break;
                }
            }
            self.limit = (self.scroll + 75 - bottom).max(0);
            ui.clip(None);
            ui.fill(Rect(SIDE + 16, h - 100, w - SIDE - 136, 52), PANEL);
            ui.clip(Some(Rect(SIDE + 30, h - 100, w - SIDE - 164, 52)));
            if c.draft.is_empty() {
                ui.text(
                    SIDE + 30,
                    h - 84,
                    if self.bot || self.personal {
                        "Write a reply…"
                    } else {
                        "Write a note…"
                    },
                    1,
                    MUTED,
                )?;
            } else {
                let tail = c
                    .draft
                    .chars()
                    .rev()
                    .take(200)
                    .collect::<Vec<_>>()
                    .into_iter()
                    .rev()
                    .collect::<String>();
                let label = ui.label(&(tail + "|"), 1, WHITE, 0)?;
                label.draw((SIDE + 30).min(w - 134 - label.w), h - 84)?;
            }
            ui.clip(None);
            ui.fill(
                Rect(w - 108, h - 100, 92, 52),
                if self.busy { MUTED } else { ORANGE },
            );
            ui.text(
                w - 82,
                h - 84,
                if self.bot || self.personal {
                    "Send"
                } else {
                    "Save"
                },
                1,
                0x131b27,
            )?;
        } else {
            ui.text(
                SIDE + 22,
                22,
                if self.personal {
                    "Telegram"
                } else {
                    "Bot inbox"
                },
                2,
                WHITE,
            )?;
            ui.text(
                SIDE + 22,
                110,
                if self.personal {
                    "Waiting for conversations…"
                } else {
                    "Message your bot, then click Refresh."
                },
                1,
                MUTED,
            )?;
        }
        ui.fill(Rect(0, h - 34, w, 34), 0x0c121c);
        ui.text(16, h - 26, &self.status, 0, MUTED)?;
        ui.present();
        Ok(())
    }
}

fn login(ui: &Window, account: &mut Account, dirty: bool) -> Result<bool> {
    let (w, h) = ui.size();
    let x = w / 2 - 244;
    let y = h / 2 - 154;
    let confirm = account.stage == Stage::Confirm;
    if dirty {
        ui.fill(Rect(0, 0, w, h), 0x101823);
        ui.fill(Rect(x, y, 488, 286), PANEL);
        ui.fill(Rect(x, y, 488, 4), ORANGE);
        ui.text(x + 28, y + 26, "Teleforge   /   Personal account", 2, WHITE)?;
        ui.text(x + 28, y + 80, account.stage.prompt(), 1, MUTED)?;
        if account.stage.input() {
            ui.fill(Rect(x + 28, y + 118, 432, 48), 0x101823);
            let value = match account.stage {
                Stage::Password | Stage::Code | Stage::EmailCode => {
                    "•".repeat(account.field.chars().count())
                }
                _ => account.field.clone(),
            };
            ui.clip(Some(Rect(x + 38, y + 118, 410, 48)));
            let t = ui.label(&(value + "|"), 1, WHITE, 0)?;
            t.draw((x + 38).min(x + 448 - t.w), y + 132)?;
            ui.clip(None);
        }
        if account.stage.input() || confirm {
            ui.fill(
                Rect(x + 28, y + 200, 432, 48),
                if account.waiting { MUTED } else { ORANGE },
            );
            ui.text(
                x + 198,
                y + 214,
                if account.waiting {
                    "Waiting…"
                } else if confirm {
                    "Log out"
                } else {
                    "Continue"
                },
                1,
                0x101823,
            )?;
        }
        if confirm {
            ui.text(
                x + 28,
                y + 138,
                "Esc to cancel • local notebooks are not affected",
                0,
                WHITE,
            )?;
        }
        ui.text(16, h - 26, &account.status, 0, MUTED)?;
        ui.present();
    }
    let event = ui.event();
    match event {
        Event::Quit if confirm && !account.waiting => account.stage = Stage::Ready,
        Event::Quit => return Ok(false),
        Event::Input(text) if account.stage.input() && !account.waiting => account.field.extend(
            text.chars()
                .filter(|c| !c.is_control())
                .take(256 - account.field.chars().count()),
        ),
        Event::Back => {
            account.field.pop();
        }
        Event::Send if !confirm => {
            if let Err(e) = account.submit() {
                account.status = e.to_string()
            }
        }
        Event::Click(a, b) if (x + 28..x + 460).contains(&a) && (y + 200..y + 248).contains(&b) => {
            if let Err(e) = account.submit() {
                account.status = e.to_string()
            }
        }
        _ => {}
    }
    Ok(true)
}
pub fn run(bot: bool, smoke: bool) -> Result<()> {
    start(bot, smoke, false)
}
pub fn start(bot: bool, smoke: bool, personal: bool) -> Result<()> {
    let mut account = if personal {
        Some(Account::open()?)
    } else {
        None
    };
    if bot && env::var("TELEGRAM_BOT_TOKEN").is_err() {
        return Err("set TELEGRAM_BOT_TOKEN first".into());
    }
    let ui = Window::open()?;
    let mut a = App {
        chats: if bot || personal {
            Vec::new()
        } else if smoke {
            vec![Chat {
                title: "Smoke test".into(),
                lines: vec![(false, "Received".into()), (true, "Sent".into())],
                ..Default::default()
            }]
        } else {
            inbox::local()?
        },
        active: 0,
        first: 0,
        scroll: 0,
        limit: 0,
        seen: HashSet::new(),
        bot,
        personal,
        busy: false,
        status: "Offline • Local notes only".into(),
    };
    let (tx, rx) = mpsc::channel();
    let mut task = bot.then_some(Task::Refresh);
    let mut dirty = true;
    loop {
        if let Some(session) = account.as_mut() {
            dirty |= session.poll(&mut a.chats, a.active)?;
            if session.stage != Stage::Ready {
                if !login(&ui, session, dirty)? {
                    return Ok(());
                }
                dirty = true;
                continue;
            }
            a.status = session.status.clone();
            a.busy = session.pending.is_some();
        }
        if let Some(job) = task.take() {
            a.busy = true;
            a.status = "Telegram bot • Connecting…".into();
            let tx = tx.clone();
            thread::spawn(move || {
                let _ = tx.send(inbox::execute(job).map_err(|e| e.to_string()));
            });
        }
        if let Ok(result) = rx.try_recv() {
            a.busy = false;
            dirty = true;
            match result {
                Ok(reply) => a.accept(reply),
                Err(e) => a.status = format!("Telegram error: {e}"),
            }
        }
        if dirty {
            a.render(&ui)?;
            dirty = false;
        }
        if smoke {
            println!("OK: native window and message thread rendered");
            return Ok(());
        }
        let (w, h) = ui.size();
        let event = match ui.event() {
            Event::Click(x, y) if x >= w - 108 && x < w - 16 && (h - 100..h - 48).contains(&y) => {
                Event::Send
            }
            other => other,
        };
        match event {
            Event::Quit => return Ok(()),
            Event::Idle => continue,
            Event::Click(x, y) if x < SIDE => {
                if y < 74 {
                    if x >= 150 && !a.busy {
                        if bot {
                            task = Some(Task::Refresh)
                        } else if let Some(session) = account.as_mut() {
                            session.stage = Stage::Confirm;
                        } else {
                            match Account::open() {
                                Ok(session) => {
                                    a.chats.clear();
                                    a.active = 0;
                                    a.first = 0;
                                    a.scroll = 0;
                                    a.personal = true;
                                    account = Some(session);
                                }
                                Err(e) => a.status = e.to_string(),
                            }
                        }
                    }
                } else if y < h - 34 {
                    let i = a.first + ((y - 74) / 76) as usize;
                    if i < a.chats.len() {
                        a.active = i;
                        a.scroll = 0;
                        a.chats[i].unread = 0;
                        if let Some(session) = account.as_mut() {
                            session.load(a.chats[i].id)?;
                        }
                    }
                }
            }
            Event::Scroll(x, d) if x < SIDE => {
                a.first = a.first.saturating_add_signed(-(d as isize)).min(
                    a.chats
                        .len()
                        .saturating_sub(((h - 108) / 76).max(1) as usize),
                );
            }
            Event::Scroll(_, d) => a.scroll = (a.scroll + d * 60).clamp(0, a.limit),
            other => {
                if let Some(c) = a.chats.get_mut(a.active) {
                    match other {
                        Event::Input(s) => {
                            c.draft
                                .extend(s.chars().take(4096 - c.draft.chars().count()).map(|ch| {
                                    if ch.is_control() {
                                        ' '
                                    } else {
                                        ch
                                    }
                                }))
                        }
                        Event::Back => {
                            c.draft.pop();
                        }
                        Event::Send if !a.busy && !c.draft.trim().is_empty() => {
                            let text = c.draft.trim().to_owned();
                            if let Some(session) = account.as_mut() {
                                session.reply(c.id, text)?;
                                a.scroll = 0;
                            } else if bot {
                                task = Some(Task::Send(c.id, text))
                            } else {
                                match inbox::save(c.id, &text) {
                                    Ok(()) => {
                                        c.lines.push((true, text));
                                        c.draft.clear();
                                        a.scroll = 0;
                                        a.status = "Offline • Saved locally".into()
                                    }
                                    Err(e) => a.status = format!("Save failed: {e}"),
                                }
                            }
                        }
                        _ => {}
                    }
                }
            }
        }
        dirty = true;
    }
}
