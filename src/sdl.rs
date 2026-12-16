//! Minimal SDL2 ABI. All handles stay on the window thread.
use crate::Result;
use std::{
    ffi::{c_void, CStr, CString},
    ptr::null_mut,
};
type Handle = *mut c_void;
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Rect(pub i32, pub i32, pub i32, pub i32);
#[repr(C)]
struct Color(u8, u8, u8, u8);
// SDL_Event is a 56-byte union on Linux x86_64. Key, text, button and
// wheel events share the initial type/timestamp/windowID words.
#[repr(C, align(8))]
struct Raw([i32; 14]);
#[link(name = "SDL2")]
extern "C" {
    fn SDL_Init(flags: u32) -> i32;
    fn SDL_Quit();
    fn SDL_GetError() -> *const i8;
    fn SDL_CreateWindow(title: *const i8, x: i32, y: i32, w: i32, h: i32, flags: u32) -> Handle;
    fn SDL_SetWindowMinimumSize(win: Handle, w: i32, h: i32);
    fn SDL_DestroyWindow(win: Handle);
    fn SDL_CreateRenderer(win: Handle, index: i32, flags: u32) -> Handle;
    fn SDL_DestroyRenderer(r: Handle);
    fn SDL_GetRendererOutputSize(r: Handle, w: *mut i32, h: *mut i32) -> i32;
    fn SDL_SetRenderDrawColor(r: Handle, a: u8, b: u8, c: u8, d: u8) -> i32;
    fn SDL_RenderFillRect(r: Handle, rect: *const Rect) -> i32;
    fn SDL_RenderSetClipRect(r: Handle, rect: *const Rect) -> i32;
    fn SDL_RenderPresent(r: Handle);
    fn SDL_CreateTextureFromSurface(r: Handle, s: Handle) -> Handle;
    fn SDL_QueryTexture(t: Handle, f: *mut u32, a: *mut i32, w: *mut i32, h: *mut i32) -> i32;
    fn SDL_RenderCopy(r: Handle, t: Handle, src: *const Rect, dst: *const Rect) -> i32;
    fn SDL_FreeSurface(s: Handle);
    fn SDL_DestroyTexture(t: Handle);
    fn SDL_StartTextInput();
    fn SDL_WaitEventTimeout(event: *mut Raw, ms: i32) -> i32;
    fn SDL_GetClipboardText() -> *mut i8;
    fn SDL_free(p: Handle);
    fn SDL_GetMouseState(x: *mut i32, y: *mut i32) -> u32;
}
#[link(name = "SDL2_ttf")]
extern "C" {
    fn TTF_Init() -> i32;
    fn TTF_Quit();
    fn TTF_OpenFont(path: *const i8, size: i32) -> Handle;
    fn TTF_CloseFont(f: Handle);
    fn TTF_RenderUTF8_Blended_Wrapped(
        f: Handle,
        text: *const i8,
        color: Color,
        width: u32,
    ) -> Handle;
}
pub enum Event {
    Quit,
    Click(i32, i32),
    Scroll(i32, i32),
    Input(String),
    Back,
    Send,
    Refresh,
    Idle,
}
pub struct Window {
    win: Handle,
    r: Handle,
    fonts: [Handle; 3],
}
fn error() -> Box<dyn std::error::Error> {
    unsafe {
        CStr::from_ptr(SDL_GetError())
            .to_string_lossy()
            .into_owned()
            .into()
    }
}
fn color(c: u32) -> Color {
    Color((c >> 16) as u8, (c >> 8) as u8, c as u8, 255)
}
impl Window {
    pub fn open() -> Result<Self> {
        unsafe {
            if SDL_Init(32) != 0 || TTF_Init() != 0 {
                return Err(error());
            }
            let mut ui = Self {
                win: null_mut(),
                r: null_mut(),
                fonts: [null_mut(); 3],
            };
            ui.win = SDL_CreateWindow(
                b"Teleforge\0".as_ptr().cast(),
                0x2fff0000,
                0x2fff0000,
                980,
                680,
                32,
            );
            if ui.win.is_null() {
                return Err(error());
            }
            SDL_SetWindowMinimumSize(ui.win, 680, 400);
            ui.r = SDL_CreateRenderer(ui.win, -1, 0);
            if ui.r.is_null() {
                return Err(error());
            }
            for (i, size) in [14, 16, 20].into_iter().enumerate() {
                let name = if i == 2 {
                    "DejaVuSans-Bold.ttf"
                } else {
                    "DejaVuSans.ttf"
                };
                for dir in ["/usr/share/fonts/TTF", "/usr/share/fonts/truetype/dejavu"] {
                    let path = CString::new(format!("{dir}/{name}"))?;
                    ui.fonts[i] = TTF_OpenFont(path.as_ptr(), size);
                    if !ui.fonts[i].is_null() {
                        break;
                    }
                }
                if ui.fonts[i].is_null() {
                    return Err("install ttf-dejavu".into());
                }
            }
            SDL_StartTextInput();
            Ok(ui)
        }
    }
    pub fn size(&self) -> (i32, i32) {
        let (mut w, mut h) = (0, 0);
        unsafe {
            SDL_GetRendererOutputSize(self.r, &mut w, &mut h);
        }
        (w, h)
    }
    pub fn fill(&self, rect: Rect, c: u32) {
        let Color(r, g, b, a) = color(c);
        unsafe {
            SDL_SetRenderDrawColor(self.r, r, g, b, a);
            SDL_RenderFillRect(self.r, &rect);
        }
    }
    pub fn clip(&self, area: Option<Rect>) {
        unsafe {
            SDL_RenderSetClipRect(self.r, area.as_ref().map_or(std::ptr::null(), |r| r));
        }
    }
    pub fn present(&self) {
        unsafe { SDL_RenderPresent(self.r) }
    }
    pub fn text(&self, x: i32, y: i32, s: &str, font: usize, c: u32) -> Result<()> {
        if !s.is_empty() {
            self.label(s, font, c, 0)?.draw(x, y)?;
        }
        Ok(())
    }
    pub fn label(&self, s: &str, font: usize, c: u32, width: u32) -> Result<Label<'_>> {
        unsafe {
            let text = CString::new(s.replace('\0', "�"))?;
            let surface =
                TTF_RenderUTF8_Blended_Wrapped(self.fonts[font], text.as_ptr(), color(c), width);
            if surface.is_null() {
                return Err(error());
            }
            let t = SDL_CreateTextureFromSurface(self.r, surface);
            SDL_FreeSurface(surface);
            if t.is_null() {
                return Err(error());
            }
            let mut l = Label {
                ui: self,
                t,
                w: 0,
                h: 0,
            };
            if SDL_QueryTexture(t, null_mut(), null_mut(), &mut l.w, &mut l.h) != 0 {
                return Err(error());
            }
            Ok(l)
        }
    }
    pub fn event(&self) -> Event {
        unsafe {
            let mut raw = Raw([0; 14]);
            if SDL_WaitEventTimeout(&mut raw, 120) == 0 {
                return Event::Idle;
            }
            let a = raw.0;
            match a[0] {
                0x100 => Event::Quit,
                0x401 if a[4] & 255 == 1 => Event::Click(a[5], a[6]),
                0x403 => {
                    let mut x = 0;
                    SDL_GetMouseState(&mut x, null_mut());
                    Event::Scroll(x, a[5])
                }
                0x303 => {
                    let bytes = a[3..11]
                        .iter()
                        .flat_map(|v| v.to_ne_bytes())
                        .take_while(|b| *b != 0)
                        .collect::<Vec<_>>();
                    Event::Input(String::from_utf8_lossy(&bytes).into_owned())
                }
                0x300 => match a[5] {
                    27 => Event::Quit,
                    8 => Event::Back,
                    13 | 1073741912 => Event::Send,
                    118 if a[6] & 0xc0 != 0 => {
                        let p = SDL_GetClipboardText();
                        if p.is_null() {
                            return Event::Idle;
                        }
                        let s = CStr::from_ptr(p).to_string_lossy().into_owned();
                        SDL_free(p.cast());
                        Event::Input(s)
                    }
                    _ => Event::Idle,
                },
                0x200 => Event::Refresh,
                _ => Event::Idle,
            }
        }
    }
}
pub struct Label<'a> {
    ui: &'a Window,
    t: Handle,
    pub w: i32,
    pub h: i32,
}
impl Label<'_> {
    pub fn draw(&self, x: i32, y: i32) -> Result<()> {
        if unsafe {
            SDL_RenderCopy(
                self.ui.r,
                self.t,
                std::ptr::null(),
                &Rect(x, y, self.w, self.h),
            )
        } != 0
        {
            return Err(error());
        }
        Ok(())
    }
}
impl Drop for Label<'_> {
    fn drop(&mut self) {
        unsafe { SDL_DestroyTexture(self.t) }
    }
}
impl Drop for Window {
    fn drop(&mut self) {
        unsafe {
            for f in self.fonts {
                if !f.is_null() {
                    TTF_CloseFont(f)
                }
            }
            if !self.r.is_null() {
                SDL_DestroyRenderer(self.r)
            }
            if !self.win.is_null() {
                SDL_DestroyWindow(self.win)
            }
            TTF_Quit();
            SDL_Quit();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    // Use the actual SDL event queue and a private data directory, not a
    // developer's desktop or notebooks. Run in a dedicated test process.
    #[test]
    #[ignore = "requires an isolated SDL dummy driver process"]
    fn notebook_roundtrip() -> Result<()> {
        extern "C" {
            fn SDL_PushEvent(event: *mut Raw) -> i32;
        }
        assert_eq!(std::env::var("SDL_VIDEODRIVER")?, "dummy");
        let dir = std::env::temp_dir().join(format!("teleforge-test-{}", std::process::id()));
        std::fs::create_dir(&dir)?;
        std::env::set_var("XDG_DATA_HOME", &dir);
        // Initialize before queueing so the events are available at window creation.
        unsafe {
            assert_eq!(SDL_Init(32), 0);
        }
        let mut click = Raw([0; 14]);
        click.0[0] = 0x401;
        click.0[4] = 1;
        click.0[5] = 50;
        click.0[6] = 180;
        let mut text = Raw([0; 14]);
        text.0[0] = 0x303;
        text.0[3] = i32::from_ne_bytes(*b"Rust");
        let mut enter = Raw([0; 14]);
        enter.0[0] = 0x300;
        enter.0[5] = 13;
        let mut quit = Raw([0; 14]);
        quit.0[0] = 0x100;
        for mut event in [click, text, enter, quit] {
            unsafe {
                assert_eq!(SDL_PushEvent(&mut event), 1);
            }
        }
        crate::desktop::run(false, false)?;
        let chats = crate::inbox::local()?;
        assert!(chats[0].lines.is_empty());
        assert_eq!(chats[1].lines, vec![(true, "Rust".into())]);
        std::fs::remove_dir_all(dir)?;
        Ok(())
    }
}
