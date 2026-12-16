//! Single-owner Rust adapter to TDLib's public td_json_client.h interface.
use std::{
    ffi::{c_char, c_void, CStr, CString},
    ptr::NonNull,
};
#[link(name = "tdjson")]
extern "C" {
    fn td_json_client_create() -> *mut c_void;
    fn td_json_client_send(client: *mut c_void, query: *const c_char);
    fn td_json_client_receive(client: *mut c_void, timeout: f64) -> *const c_char;
    fn td_json_client_destroy(client: *mut c_void);
    fn td_set_log_verbosity_level(level: i32);
}
pub struct Client(NonNull<c_void>);
impl Client {
    pub fn open() -> Option<Self> {
        unsafe {
            td_set_log_verbosity_level(0);
            NonNull::new(td_json_client_create()).map(Self)
        }
    }
    pub fn send(&mut self, json: &str) -> Result<(), std::ffi::NulError> {
        let s = CString::new(json)?;
        unsafe { td_json_client_send(self.0.as_ptr(), s.as_ptr()) };
        Ok(())
    }
    // The returned data is valid only until the next receive on this thread.
    pub fn receive(&mut self, timeout: f64) -> Option<String> {
        unsafe {
            let p = td_json_client_receive(self.0.as_ptr(), timeout);
            if p.is_null() {
                None
            } else {
                Some(CStr::from_ptr(p).to_string_lossy().into_owned())
            }
        }
    }
}
impl Drop for Client {
    fn drop(&mut self) {
        unsafe { td_json_client_destroy(self.0.as_ptr()) }
    }
}
