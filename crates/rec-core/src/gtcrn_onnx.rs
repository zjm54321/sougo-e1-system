//! Load-time-only protobuf reader for the pinned ONNX artifact.
use std::collections::HashMap;
use std::io::{Error, ErrorKind, Result};

fn invalid() -> Error {
    Error::new(ErrorKind::InvalidData, "malformed GTCRN ONNX protobuf")
}

#[derive(Clone, Copy)]
pub enum Value<'a> {
    Int(u64),
    Bytes(&'a [u8]),
}

impl<'a> Value<'a> {
    pub fn bytes(self) -> Result<&'a [u8]> {
        match self {
            Self::Bytes(b) => Ok(b),
            _ => Err(invalid()),
        }
    }
    pub fn text(self) -> Result<&'a str> {
        std::str::from_utf8(self.bytes()?).map_err(|_| invalid())
    }
    pub fn int(self) -> Result<u64> {
        match self {
            Self::Int(i) => Ok(i),
            _ => Err(invalid()),
        }
    }
}

fn varint(data: &mut &[u8]) -> Result<u64> {
    let mut value = 0;
    for shift in (0..70).step_by(7) {
        let (&byte, tail) = data.split_first().ok_or_else(invalid)?;
        *data = tail;
        if shift == 63 && byte > 1 {
            return Err(invalid());
        }
        value |= u64::from(byte & 127) << shift;
        if byte < 128 {
            return Ok(value);
        }
    }
    Err(invalid())
}

pub fn fields(mut data: &[u8]) -> Result<Vec<(u64, Value<'_>)>> {
    let mut result = Vec::new();
    while !data.is_empty() {
        let key = varint(&mut data)?;
        let wire = key & 7;
        let value = if wire == 0 {
            Value::Int(varint(&mut data)?)
        } else {
            let len = match wire {
                1 => 8,
                2 => usize::try_from(varint(&mut data)?).map_err(|_| invalid())?,
                5 => 4,
                _ => return Err(invalid()),
            };
            let part = data.get(..len).ok_or_else(invalid)?;
            data = &data[len..];
            Value::Bytes(part)
        };
        result.push((key >> 3, value));
    }
    Ok(result)
}

pub struct Tensor {
    pub dims: Vec<usize>,
    pub values: Vec<f32>,
}

pub struct Node {
    pub name: String,
    pub op: String,
    pub inputs: Vec<String>,
    pub outputs: Vec<String>,
}

pub struct Model {
    pub tensors: HashMap<String, Tensor>,
    pub nodes: Vec<Node>,
}

impl Model {
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        let graph = fields(bytes)?
            .into_iter()
            .find(|(id, _)| *id == 7)
            .ok_or_else(invalid)?
            .1
            .bytes()?;
        let mut tensors = HashMap::new();
        let mut nodes = Vec::new();
        for (id, value) in fields(graph)? {
            if id == 5 {
                let mut name = String::new();
                let mut dims = Vec::new();
                let mut kind = 0;
                let mut raw = &[][..];
                let mut values = Vec::new();
                for (id, value) in fields(value.bytes()?)? {
                    match id {
                        1 => match value {
                            Value::Int(n) => dims.push(n as usize),
                            Value::Bytes(mut b) => {
                                while !b.is_empty() {
                                    dims.push(varint(&mut b)? as usize);
                                }
                            }
                        },
                        2 => kind = value.int()?,
                        4 => {
                            for b in value.bytes()?.chunks_exact(4) {
                                values.push(f32::from_le_bytes([b[0], b[1], b[2], b[3]]));
                            }
                        }
                        8 => name = value.text()?.to_owned(),
                        9 => raw = value.bytes()?,
                        _ => {}
                    }
                }
                if kind == 1 {
                    if !raw.is_empty() {
                        if raw.len() % 4 != 0 {
                            return Err(invalid());
                        }
                        values = raw
                            .chunks_exact(4)
                            .map(|b| f32::from_le_bytes([b[0], b[1], b[2], b[3]]))
                            .collect();
                    }
                    if dims.iter().product::<usize>() != values.len() {
                        return Err(invalid());
                    }
                    tensors.insert(name, Tensor { dims, values });
                }
            } else if id == 1 {
                let mut node = Node {
                    name: String::new(),
                    op: String::new(),
                    inputs: Vec::new(),
                    outputs: Vec::new(),
                };
                for (id, value) in fields(value.bytes()?)? {
                    match id {
                        1 => node.inputs.push(value.text()?.to_owned()),
                        2 => node.outputs.push(value.text()?.to_owned()),
                        3 => node.name = value.text()?.to_owned(),
                        4 => node.op = value.text()?.to_owned(),
                        // Attributes are printed by the inspection example directly;
                        // inference is specialized to the SHA-pinned graph.
                        _ => {}
                    }
                }
                nodes.push(node);
            }
        }
        Ok(Self { tensors, nodes })
    }
}
