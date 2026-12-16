//! Legacy Bot API transport. Link the system TLS-enabled library, never spawn a shell.
use crate::{api::Request, Result};
use std::{
    ffi::{c_long, c_void, CString},
    sync::OnceLock,
};
type Handle = *mut c_void;
#[link(name = "curl")]
extern "C" {
    fn curl_global_init(flags: c_long) -> i32;
    fn curl_easy_init() -> Handle;
    fn curl_easy_setopt(h: Handle, option: i32, ...) -> i32;
    fn curl_easy_perform(h: Handle) -> i32;
    fn curl_easy_cleanup(h: Handle);
}
struct Transfer(Handle);
impl Drop for Transfer {
    fn drop(&mut self) {
        unsafe { curl_easy_cleanup(self.0) }
    }
}
unsafe extern "C" fn write(ptr: *const u8, size: usize, n: usize, data: Handle) -> usize {
    let buf = &mut *data.cast::<Vec<u8>>();
    let len = size.saturating_mul(n);
    if len == 0 || len > 16 * 1024 * 1024 - buf.len() {
        return 0;
    }
    buf.extend_from_slice(std::slice::from_raw_parts(ptr, len));
    len
}
fn init() -> Result<Transfer> {
    static INIT: OnceLock<i32> = OnceLock::new();
    if *INIT.get_or_init(|| unsafe { curl_global_init(3) }) != 0 {
        return Err("HTTPS initialization failed".into());
    }
    let h = unsafe { curl_easy_init() };
    if h.is_null() {
        return Err("HTTPS allocation failed".into());
    }
    Ok(Transfer(h))
}
pub fn post(token: &str, request: Request) -> Result<Vec<u8>> {
    let (id, secret) = token.split_once(':').ok_or("invalid token format")?;
    if id.is_empty()
        || secret.is_empty()
        || !id.bytes().all(|b| b.is_ascii_digit())
        || !secret
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"-_".contains(&b))
    {
        return Err("invalid token format".into());
    }
    let url = CString::new(format!(
        "https://api.telegram.org/bot{token}/{}",
        request.method
    ))?;
    let body = CString::new(request.body)?;
    let mut bytes = Vec::<u8>::new();
    let h = init()?;
    // CURLOPT_URL, POSTFIELDS, TIMEOUT, NOSIGNAL, WRITEDATA, WRITEFUNCTION.
    // All pointers live until the synchronous transfer is complete. Redirects are off.
    unsafe {
        if curl_easy_setopt(h.0, 10002, url.as_ptr()) != 0
            || curl_easy_setopt(h.0, 10015, body.as_ptr()) != 0
            || curl_easy_setopt(h.0, 13, 30 as c_long) != 0
            || curl_easy_setopt(h.0, 99, 1 as c_long) != 0
            || curl_easy_setopt(h.0, 10001, (&mut bytes as *mut Vec<u8>).cast::<c_void>()) != 0
            || curl_easy_setopt(
                h.0,
                20011,
                write as unsafe extern "C" fn(*const u8, usize, usize, Handle) -> usize,
            ) != 0
        {
            return Err("HTTPS setup failed".into());
        }
        let code = curl_easy_perform(h.0);
        if code != 0 {
            return Err(format!("HTTPS request failed ({code})").into());
        }
    }
    Ok(bytes)
}
pub fn decode(data: &[u8]) -> Result<String> {
    let v = json::parse(std::str::from_utf8(data)?)?;
    if v["ok"] != true || !v.has_key("result") {
        return Err(format!("Telegram error {}: {}", v["error_code"], v["description"]).into());
    }
    Ok(v["result"].dump() + "\n")
}
pub fn check() -> Result<()> {
    let _handle = init()?;
    if decode(br#"{"ok":true,"result":42}"#)?.trim() != "42" {
        return Err("JSON check failed".into());
    }
    Ok(())
}
#[test]
fn responses() {
    check().unwrap();
    assert!(decode(br#"{"ok":false,"error_code":403}"#).is_err());
    assert!(decode(b"invalid").is_err());
}
