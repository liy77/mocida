//! Versioned, bounded stdin/stdout protocol for the native renderer only.
//! Request IDs are separate from signal IDs. The UI thread alone accesses Form.
use std::{
    io::{self, BufRead, BufReader, Read, Write},
    sync::mpsc::{self, Receiver, TryRecvError},
    thread,
};

const MAX_LINE_BYTES: usize = 8192;

pub(super) enum Request {
    Get { seq: i64, id: u16 },
    Set { seq: i64, id: u16, value: i32 },
    GetStr { seq: i64, id: u16 },
    SetStr { seq: i64, id: u16, value: String },
    GetNamed { seq: i64, name: String },
    SetNamed { seq: i64, name: String, value: i32 },
    GetNamedStr { seq: i64, name: String },
    SetNamedStr { seq: i64, name: String, value: String },
}

pub(super) enum Reply {
    Int { status: i32, value: i32 },
    Str { status: i32, value: String },
}

impl Request {
    pub(super) fn seq(&self) -> i64 {
        match self {
            Self::Get { seq, .. }
            | Self::Set { seq, .. }
            | Self::GetStr { seq, .. }
            | Self::SetStr { seq, .. }
            | Self::GetNamed { seq, .. }
            | Self::SetNamed { seq, .. }
            | Self::GetNamedStr { seq, .. }
            | Self::SetNamedStr { seq, .. } => *seq,
        }
    }
    pub(super) fn signal_name(&self) -> String {
        match self {
            Self::Get { id, .. }
            | Self::Set { id, .. }
            | Self::GetStr { id, .. }
            | Self::SetStr { id, .. } => format!("mika_bridge_{id}"),
            Self::GetNamed { name, .. }
            | Self::SetNamed { name, .. }
            | Self::GetNamedStr { name, .. }
            | Self::SetNamedStr { name, .. } => name.clone(),
        }
    }
}

fn valid_signal_name(name: &str) -> bool {
    let bytes = name.as_bytes();
    if bytes.is_empty() || bytes.len() > 64 {
        return false;
    }
    let first = bytes[0];
    if !(first.is_ascii_alphabetic() || first == b'_') {
        return false;
    }
    bytes
        .iter()
        .all(|&b| b.is_ascii_alphanumeric() || b == b'_')
}

fn hex_nibble(b: u8) -> Option<u8> {
    match b {
        b'0'..=b'9' => Some(b - b'0'),
        b'a'..=b'f' => Some(b - b'a' + 10),
        b'A'..=b'F' => Some(b - b'A' + 10),
        _ => None,
    }
}

fn decode_hex_utf8(hex: &str) -> Option<String> {
    let bytes = hex.as_bytes();
    if bytes.len() % 2 != 0 {
        return None;
    }
    let mut out = Vec::with_capacity(bytes.len() / 2);
    for pair in bytes.chunks_exact(2) {
        let hi = hex_nibble(pair[0])?;
        let lo = hex_nibble(pair[1])?;
        out.push((hi << 4) | lo);
    }
    String::from_utf8(out).ok()
}

fn encode_hex(text: &str) -> String {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    let mut out = String::with_capacity(text.len() * 2);
    for &b in text.as_bytes() {
        out.push(HEX[(b >> 4) as usize] as char);
        out.push(HEX[(b & 0x0f) as usize] as char);
    }
    out
}

fn parse(line: &str) -> Option<Request> {
    let mut parts = line.split_ascii_whitespace();
    let operation = parts.next()?;
    let seq: i64 = parts.next()?.parse().ok()?;
    if seq <= 0 {
        return None;
    }
    let request = match operation {
        "GET" | "SET" | "GETS" | "SETS" => {
            let id: u16 = parts.next()?.parse().ok()?;
            if !(1..=256).contains(&id) {
                return None;
            }
            match operation {
                "GET" => Request::Get { seq, id },
                "SET" => Request::Set {
                    seq,
                    id,
                    value: parts.next()?.parse().ok()?,
                },
                "GETS" => Request::GetStr { seq, id },
                "SETS" => {
                    let hex = parts.next().unwrap_or("");
                    let value = if hex.is_empty() {
                        String::new()
                    } else {
                        decode_hex_utf8(hex)?
                    };
                    Request::SetStr { seq, id, value }
                }
                _ => unreachable!(),
            }
        }
        "GETN" | "SETN" | "GETSN" | "SETSN" => {
            let name = parts.next()?;
            if !valid_signal_name(name) {
                return None;
            }
            let name = name.to_string();
            match operation {
                "GETN" => Request::GetNamed { seq, name },
                "SETN" => Request::SetNamed {
                    seq,
                    name,
                    value: parts.next()?.parse().ok()?,
                },
                "GETSN" => Request::GetNamedStr { seq, name },
                "SETSN" => {
                    let hex = parts.next().unwrap_or("");
                    let value = if hex.is_empty() {
                        String::new()
                    } else {
                        decode_hex_utf8(hex)?
                    };
                    Request::SetNamedStr { seq, name, value }
                }
                _ => unreachable!(),
            }
        }
        _ => return None,
    };
    if parts.next().is_some() {
        return None;
    }
    Some(request)
}

pub(super) struct Pipe {
    rx: Receiver<Request>,
    last_seq: i64,
    announced: bool,
}

impl Pipe {
    pub(super) fn open() -> Self {
        let (tx, rx) = mpsc::sync_channel(1);
        thread::spawn(move || {
            let mut input = BufReader::new(io::stdin().lock());
            loop {
                let mut line = Vec::with_capacity(128);
                let Ok(n) = (&mut input)
                    .take((MAX_LINE_BYTES + 1) as u64)
                    .read_until(b'\n', &mut line)
                else {
                    break;
                };
                if n == 0 || n > MAX_LINE_BYTES || line.last() != Some(&b'\n') {
                    break;
                }
                let Some(req) = std::str::from_utf8(&line).ok().and_then(parse) else {
                    break;
                };
                if tx.send(req).is_err() {
                    break;
                }
            }
        });
        Self {
            rx,
            last_seq: 0,
            announced: false,
        }
    }
    pub(super) fn ready(&mut self, backend: &str) -> io::Result<()> {
        if !self.announced {
            let mut out = io::stdout().lock();
            writeln!(out, "__MIKASA_SIGNAL_READY__:1:{backend}")?;
            out.flush()?;
            self.announced = true;
        }
        Ok(())
    }
    pub(super) fn request(&mut self) -> Result<Option<Request>, ()> {
        match self.rx.try_recv() {
            Ok(req) if req.seq() > self.last_seq => {
                self.last_seq = req.seq();
                Ok(Some(req))
            }
            Ok(_) | Err(TryRecvError::Disconnected) => Err(()),
            Err(TryRecvError::Empty) => Ok(None),
        }
    }
    pub(super) fn reply(&mut self, seq: i64, reply: Reply) -> io::Result<()> {
        let mut out = io::stdout().lock();
        match reply {
            Reply::Int { status, value } => {
                writeln!(out, "__MIKASA_SIGNAL_REPLY__:1:{seq}:{status}:{value}")?;
            }
            Reply::Str { status, value } => {
                let hex = encode_hex(&value);
                writeln!(out, "__MIKASA_SIGNAL_SREPLY__:1:{seq}:{status}:{hex}")?;
            }
        }
        out.flush()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_integer_string_and_named_protocol() {
        assert!(matches!(
            parse("GET 1 256"),
            Some(Request::Get { seq: 1, id: 256 })
        ));
        assert!(matches!(
            parse("SET 2 1 -2147483648"),
            Some(Request::Set {
                seq: 2,
                id: 1,
                value: i32::MIN
            })
        ));
        assert!(matches!(
            parse("GETS 3 2"),
            Some(Request::GetStr { seq: 3, id: 2 })
        ));
        assert!(matches!(
            parse("SETS 4 2 4f6b"),
            Some(Request::SetStr {
                seq: 4,
                id: 2,
                ref value
            }) if value == "Ok"
        ));
        assert!(matches!(
            parse("GETN 5 screen"),
            Some(Request::GetNamed { seq: 5, ref name }) if name == "screen"
        ));
        assert!(matches!(
            parse("SETN 6 screen 2"),
            Some(Request::SetNamed { seq: 6, ref name, value: 2 }) if name == "screen"
        ));
        assert!(matches!(
            parse("GETSN 7 micName"),
            Some(Request::GetNamedStr { seq: 7, ref name }) if name == "micName"
        ));
        assert!(matches!(
            parse("SETSN 8 micName 4f6b"),
            Some(Request::SetNamedStr { seq: 8, ref name, ref value }) if name == "micName" && value == "Ok"
        ));
        for invalid in [
            "GET 0 1",
            "GET 1 257",
            "GET 1 0",
            "GET 1 1 more",
            "SET 1 1 2147483648",
            "SET 1 1 x",
            "SET 1 1",
            "GETN 1 123bad",
            "EVAL 1 1",
        ] {
            assert!(parse(invalid).is_none(), "{invalid}");
        }
    }
}
