// What Bezel calls (docs/desktop.md there). tools/build.py makes the app a package of this program.
// C only lends these texts, and the compiler does not know (gap extern_param_move): hand on a copy.
#[no_mangle]
pub extern "C" fn bezel_clack_start() -> i64 { ultravox::run() }
#[no_mangle]
pub extern "C" fn bezel_clack_window_event(window: String, event: String, json: String) -> i64 { ultravox::window_event(window.clone(), event.clone(), json.clone()) }
#[no_mangle]
pub extern "C" fn bezel_clack_stop() { desktop::stop() }
