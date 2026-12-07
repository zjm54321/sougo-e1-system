//! Board metadata, Linux discovery and the shared system process contract.
pub mod board;
pub mod discovery;
pub mod ipc;
pub mod linux;
pub mod pcm;
pub mod runtime;
pub use board::Board;
pub use discovery::*;
pub use ipc::{IpcRequest, IpcResponse, SystemEvent};
pub use runtime::*;

pub use runtime::{run_dir as RUN, state_dir as STATE, system_socket as SYSTEM_SOCKET,
    recordings_dir as RECORDINGS, config_dir as CONFIG, usb_dir as USB_STATE,
    ota_dir as OTA_STATE, build_prop as BUILD_PROP, bin_dir as BIN};
