//! Load-time lowering of the official streaming graphs into fixed-buffer kernels.
//! No protobuf parsing, shape inference, tensor allocation, or tract runs per hop.
use std::collections::HashMap;
use std::path::Path;

use crate::{Error, Result};

#[path = "gtcrn_onnx.rs"]
mod onnx;

fn bad(message: impl Into<String>) -> Error {
    Error::Denoiser(message.into())
}

#[derive(Default)]
struct Attr {
    ints: Vec<i64>,
    float: Option<f32>,
    text: String,
}

type Attributes = HashMap<String, Attr>;

fn integers(value: onnx::Value<'_>) -> Result<Vec<i64>> {
    if let onnx::Value::Int(n) = value {
        return Ok(vec![n as i64]);
    }
    let mut bytes = value.bytes()?;
    let mut result = Vec::new();
    while !bytes.is_empty() {
        let mut n = 0_u64;
        let mut ended = false;
        for shift in (0..70).step_by(7) {
            let (&b, tail) = bytes
                .split_first()
                .ok_or_else(|| bad("truncated integer"))?;
            bytes = tail;
            if shift == 63 && b > 1 {
                return Err(bad("invalid integer"));
            }
            n |= u64::from(b & 127) << shift;
            if b < 128 {
                ended = true;
                break;
            }
        }
        if !ended {
            return Err(bad("invalid integer"));
        }
        result.push(n as i64);
    }
    Ok(result)
}

/// Static shapes and integer parameters supplement the lightweight float reader.
pub(crate) struct Metadata {
    pub inputs: Vec<(String, Vec<usize>)>,
    pub outputs: Vec<(String, Vec<usize>)>,
    shapes: HashMap<String, Vec<usize>>,
    integers: HashMap<String, Vec<i64>>,
    attrs: Vec<Attributes>,
}

impl Metadata {
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        let graph = onnx::fields(bytes)?
            .into_iter()
            .find(|(id, _)| *id == 7)
            .ok_or_else(|| bad("missing ONNX graph"))?
            .1
            .bytes()?;
        let mut m = Self {
            inputs: Vec::new(),
            outputs: Vec::new(),
            shapes: HashMap::new(),
            integers: HashMap::new(),
            attrs: Vec::new(),
        };
        for (id, value) in onnx::fields(graph)? {
            match id {
                1 => {
                    let mut attrs = HashMap::new();
                    for (id, v) in onnx::fields(value.bytes()?)? {
                        if id != 5 {
                            continue;
                        }
                        let mut name = String::new();
                        let mut a = Attr::default();
                        for (id, v) in onnx::fields(v.bytes()?)? {
                            match id {
                                1 => name = v.text()?.to_owned(),
                                2 => {
                                    a.float = Some(f32::from_le_bytes(
                                        v.bytes()?
                                            .try_into()
                                            .map_err(|_| bad("invalid float attribute"))?,
                                    ))
                                }
                                3 | 8 => a.ints.extend(integers(v)?),
                                4 => a.text = v.text()?.to_owned(),
                                _ => {}
                            }
                        }
                        attrs.insert(name, a);
                    }
                    m.attrs.push(attrs);
                }
                5 => {
                    let mut name = String::new();
                    let mut kind = 0;
                    let mut ints = Vec::new();
                    let mut raw = &[][..];
                    for (id, v) in onnx::fields(value.bytes()?)? {
                        match id {
                            2 => kind = v.int()?,
                            5 | 7 => ints.extend(integers(v)?),
                            8 => name = v.text()?.to_owned(),
                            9 => raw = v.bytes()?,
                            _ => {}
                        }
                    }
                    if kind == 7 {
                        if !raw.is_empty() {
                            ints = raw
                                .chunks_exact(8)
                                .map(|b| i64::from_le_bytes(b.try_into().unwrap()))
                                .collect();
                        }
                        m.integers.insert(name, ints);
                    } else if kind == 6 {
                        if !raw.is_empty() {
                            ints = raw
                                .chunks_exact(4)
                                .map(|b| i64::from(i32::from_le_bytes(b.try_into().unwrap())))
                                .collect();
                        }
                        m.integers.insert(name, ints);
                    }
                }
                11..=13 => {
                    let mut name = String::new();
                    let mut shape = Vec::new();
                    for (id, v) in onnx::fields(value.bytes()?)? {
                        if id == 1 {
                            name = v.text()?.to_owned();
                        }
                        if id != 2 {
                            continue;
                        }
                        for (id, v) in onnx::fields(v.bytes()?)? {
                            if id != 1 {
                                continue;
                            }
                            for (id, v) in onnx::fields(v.bytes()?)? {
                                if id != 2 {
                                    continue;
                                }
                                for (id, v) in onnx::fields(v.bytes()?)? {
                                    if id != 1 {
                                        continue;
                                    }
                                    let fields = onnx::fields(v.bytes()?)?;
                                    let dim = fields
                                        .iter()
                                        .find(|(id, _)| *id == 1)
                                        .map(|(_, v)| v.int())
                                        .transpose()?
                                        .unwrap_or(1)
                                        as usize;
                                    if dim == 0 {
                                        return Err(bad(format!("non-static shape {name}")));
                                    }
                                    shape.push(dim);
                                }
                            }
                        }
                    }
                    if id == 11 {
                        m.inputs.push((name.clone(), shape.clone()));
                    }
                    if id == 12 {
                        m.outputs.push((name.clone(), shape.clone()));
                    }
                    m.shapes.insert(name, shape);
                }
                _ => {}
            }
        }
        Ok(m)
    }
}

fn integer(a: &Attributes, key: &str, default: i64) -> i64 {
    a.get(key)
        .and_then(|v| v.ints.first())
        .copied()
        .unwrap_or(default)
}

fn float(a: &Attributes, key: &str, default: f32) -> f32 {
    a.get(key).and_then(|v| v.float).unwrap_or(default)
}

fn axis(n: i64, rank: usize) -> usize {
    if n < 0 {
        (rank as i64 + n) as usize
    } else {
        n as usize
    }
}

fn coordinates(mut i: usize, shape: &[usize]) -> Vec<usize> {
    let mut c = vec![0; shape.len()];
    for (c, &d) in c.iter_mut().zip(shape).rev() {
        *c = i % d;
        i /= d;
    }
    c
}

fn offset(c: &[usize], shape: &[usize]) -> usize {
    c.iter().zip(shape).fold(0, |i, (&c, &d)| i * d + c)
}

fn broadcast(i: usize, out: &[usize], input: &[usize]) -> usize {
    let c = coordinates(i, out);
    offset(
        &c[out.len() - input.len()..]
            .iter()
            .zip(input)
            .map(|(&c, &d)| if d == 1 { 0 } else { c })
            .collect::<Vec<_>>(),
        input,
    )
}

#[derive(Clone, Copy)]
enum Element {
    Add,
    Sub,
    Mul,
    Div,
    Pow,
    Greater,
    Where,
    Sigmoid,
    Sqrt,
    Log,
    Clip,
}
#[derive(Clone, Copy)]
enum Reduction {
    Sum,
    Mean,
    L2,
}

enum Kernel {
    Copy(Vec<(usize, usize)>),
    Element {
        kind: Element,
        inputs: [usize; 3],
        map: Vec<[usize; 3]>,
        min: f32,
        max: f32,
    },
    Reduce {
        input: usize,
        map: Vec<usize>,
        kind: Reduction,
        count: usize,
    },
    Softmax {
        input: usize,
        outer: usize,
        width: usize,
        inner: usize,
    },
    Matrix {
        a: usize,
        b: usize,
        m: usize,
        k: usize,
        n: usize,
        batches: usize,
        a_offsets: Vec<usize>,
        b_offsets: Vec<usize>,
        transpose_a: bool,
        transpose_b: bool,
        packed: Vec<f32>,
        constant_b: bool,
        bias: Option<usize>,
        alpha: f32,
        beta: f32,
    },
    Conv {
        input: usize,
        weights: Vec<f32>,
        bias: Vec<f32>,
        map: Vec<usize>,
        channels: usize,
        groups: usize,
        input_group: usize,
        positions: usize,
        row: usize,
    },
    Gru {
        inputs: [usize; 6],
        sequence: usize,
        batch: usize,
        input_size: usize,
        hidden: usize,
        directions: usize,
        reverse: bool,
        scratch: Vec<f32>,
    },
}

struct Operation {
    output: usize,
    kernel: Kernel,
}

/// Each output has a distinct, preallocated slot after all its input slots.
pub(crate) struct Graph {
    slots: Vec<Vec<f32>>,
    operations: Vec<Operation>,
    inputs: Vec<usize>,
    outputs: Vec<usize>,
    scratch: Vec<f32>,
}

impl Graph {
    pub fn load(path: &Path) -> Result<Self> {
        let bytes = std::fs::read(path)?;
        Self::from_bytes(&bytes)
    }

    fn from_bytes(bytes: &[u8]) -> Result<Self> {
        let model = onnx::Model::parse(bytes)?;
        let meta = Metadata::parse(bytes)?;
        let mut shapes = meta.shapes.clone();
        let mut slots = vec![vec![0.0]];
        let mut ids = HashMap::from([(String::new(), 0)]);
        for (name, tensor) in &model.tensors {
            ids.insert(name.clone(), slots.len());
            shapes.insert(name.clone(), tensor.dims.clone());
            slots.push(tensor.values.clone());
        }
        let mut inputs = Vec::new();
        for (name, shape) in &meta.inputs {
            ids.insert(name.clone(), slots.len());
            inputs.push(slots.len());
            slots.push(vec![0.0; shape.iter().product()]);
        }
        let mut operations: Vec<Operation> = Vec::new();
        let mut max_scratch = 1;
        for (node, attrs) in model.nodes.iter().zip(&meta.attrs) {
            let output = slots.len();
            for name in &node.outputs {
                let shape = shapes
                    .get(name)
                    .ok_or_else(|| bad(format!("missing static shape {name}")))?;
                ids.insert(name.clone(), slots.len());
                slots.push(vec![0.0; shape.iter().product()]);
            }
            let get = |i: usize| -> Result<usize> {
                ids.get(node.inputs.get(i).map(String::as_str).unwrap_or(""))
                    .copied()
                    .ok_or_else(|| bad(format!("missing {} input {i}", node.name)))
            };
            let shape = |i: usize| -> Result<&[usize]> {
                shapes
                    .get(&node.inputs[i])
                    .map(Vec::as_slice)
                    .ok_or_else(|| bad("missing input shape"))
            };
            let ints = |i: usize| -> Result<&[i64]> {
                meta.integers
                    .get(node.inputs.get(i).map(String::as_str).unwrap_or(""))
                    .map(Vec::as_slice)
                    .ok_or_else(|| bad(format!("missing {} integer input {i}", node.name)))
            };
            let out = &shapes[&node.outputs[0]];
            let len = slots[output].len();
            let kernel = match node.op.as_str() {
                "Reshape" | "Squeeze" | "Unsqueeze" => {
                    Kernel::Copy((0..len).map(|i| (get(0).unwrap(), i)).collect())
                }
                "Transpose" | "Slice" | "Gather" | "Pad" | "Concat" => {
                    let mut map = Vec::with_capacity(len);
                    for i in 0..len {
                        let c = coordinates(i, out);
                        let (src, index) = match node.op.as_str() {
                            "Transpose" => {
                                let mut old = vec![0; c.len()];
                                let perm =
                                    &attrs.get("perm").ok_or_else(|| bad("missing perm"))?.ints;
                                for (&p, &v) in perm.iter().zip(&c) {
                                    old[p as usize] = v;
                                }
                                (get(0)?, offset(&old, shape(0)?))
                            }
                            "Slice" => {
                                let mut old = c;
                                let s = shape(0)?;
                                let starts = ints(1)?;
                                let axes: Vec<i64> = if node.inputs.len() > 3 {
                                    ints(3)?.to_vec()
                                } else {
                                    (0..starts.len() as i64).collect()
                                };
                                for (j, &ax) in axes.iter().enumerate() {
                                    let ax = axis(ax, s.len());
                                    let step = if node.inputs.len() > 4 {
                                        ints(4)?[j]
                                    } else {
                                        1
                                    };
                                    let start = if starts[j] < 0 {
                                        (s[ax] as i64 + starts[j]).max(0)
                                    } else {
                                        starts[j].min(s[ax] as i64)
                                    };
                                    old[ax] = (start + old[ax] as i64 * step) as usize;
                                }
                                (get(0)?, offset(&old, s))
                            }
                            "Gather" => {
                                let ax = axis(integer(attrs, "axis", 0), shape(0)?.len());
                                let mut old = c;
                                let indices = ints(1)?;
                                let ind = if indices.len() == 1 {
                                    indices[0]
                                } else {
                                    indices[old.remove(ax)]
                                };
                                old.insert(ax, axis(ind, shape(0)?[ax]));
                                (get(0)?, offset(&old, shape(0)?))
                            }
                            "Pad" => {
                                let s = shape(0)?;
                                let pads = ints(1)?;
                                let mut old = Vec::new();
                                let mut valid = true;
                                for (j, &v) in c.iter().enumerate() {
                                    let v = v as i64 - pads[j];
                                    valid &= v >= 0 && v < s[j] as i64;
                                    old.push(v.max(0) as usize);
                                }
                                if valid {
                                    (get(0)?, offset(&old, s))
                                } else {
                                    (0, 0)
                                }
                            }
                            _ => {
                                let ax = axis(integer(attrs, "axis", 0), out.len());
                                let mut old = c;
                                let mut j = 0;
                                while old[ax] >= shape(j)?[ax] {
                                    old[ax] -= shape(j)?[ax];
                                    j += 1;
                                }
                                (get(j)?, offset(&old, shape(j)?))
                            }
                        };
                        if index >= slots[src].len() {
                            return Err(bad(format!("{} index {index} out of bounds", node.name)));
                        }
                        map.push((src, index));
                    }
                    Kernel::Copy(map)
                }
                "Add" | "Sub" | "Mul" | "Div" | "Pow" | "Greater" | "Where" | "Sigmoid"
                | "Sqrt" | "Log" | "Clip" => {
                    let (kind, count) = match node.op.as_str() {
                        "Add" => (Element::Add, 2),
                        "Sub" => (Element::Sub, 2),
                        "Mul" => (Element::Mul, 2),
                        "Div" => (Element::Div, 2),
                        "Pow" => (Element::Pow, 2),
                        "Greater" => (Element::Greater, 2),
                        "Where" => (Element::Where, 3),
                        "Sigmoid" => (Element::Sigmoid, 1),
                        "Sqrt" => (Element::Sqrt, 1),
                        "Log" => (Element::Log, 1),
                        _ => (Element::Clip, 1),
                    };
                    let mut ins = [0; 3];
                    for (i, v) in ins.iter_mut().enumerate().take(count) {
                        *v = get(i)?;
                    }
                    let map = (0..len)
                        .map(|i| {
                            let mut ix = [0; 3];
                            for (j, v) in ix.iter_mut().enumerate().take(count) {
                                *v = broadcast(i, out, shape(j).unwrap());
                            }
                            ix
                        })
                        .collect();
                    let clip = |i: usize, key: &str, default| {
                        get(i)
                            .ok()
                            .filter(|&id| id != 0)
                            .map(|id| slots[id][0])
                            .unwrap_or_else(|| float(attrs, key, default))
                    };
                    Kernel::Element {
                        kind,
                        inputs: ins,
                        map,
                        min: clip(1, "min", f32::NEG_INFINITY),
                        max: clip(2, "max", f32::INFINITY),
                    }
                }
                "ReduceSum" | "ReduceMean" | "ReduceL2" => {
                    let s = shape(0)?;
                    let axes = attrs
                        .get("axes")
                        .map(|a| a.ints.clone())
                        .unwrap_or_else(|| (0..s.len() as i64).collect());
                    let axes: Vec<_> = axes.iter().map(|&a| axis(a, s.len())).collect();
                    let keep = integer(attrs, "keepdims", 1) != 0;
                    let map = (0..slots[get(0)?].len())
                        .map(|i| {
                            let c = coordinates(i, s);
                            let c: Vec<_> = c
                                .iter()
                                .enumerate()
                                .filter_map(|(j, &v)| {
                                    if axes.contains(&j) {
                                        if keep {
                                            Some(0)
                                        } else {
                                            None
                                        }
                                    } else {
                                        Some(v)
                                    }
                                })
                                .collect();
                            offset(&c, out)
                        })
                        .collect();
                    Kernel::Reduce {
                        input: get(0)?,
                        map,
                        kind: match node.op.as_str() {
                            "ReduceSum" => Reduction::Sum,
                            "ReduceMean" => Reduction::Mean,
                            _ => Reduction::L2,
                        },
                        count: axes.iter().map(|&a| s[a]).product(),
                    }
                }
                "Softmax" => {
                    let ax = axis(integer(attrs, "axis", -1), out.len());
                    Kernel::Softmax {
                        input: get(0)?,
                        outer: out[..ax].iter().product(),
                        width: out[ax],
                        inner: out[ax + 1..].iter().product(),
                    }
                }
                "MatMul" | "Gemm" => {
                    let a = shape(0)?;
                    let b = shape(1)?;
                    let ta = integer(attrs, "transA", 0) != 0;
                    let tb = integer(attrs, "transB", 0) != 0;
                    let m = a[a.len() - if ta { 1 } else { 2 }];
                    let k = a[a.len() - if ta { 2 } else { 1 }];
                    let n = b[b.len() - if tb { 2 } else { 1 }];
                    let batches = len / (m * n);
                    let batch_shape = &out[..out.len() - 2];
                    let a_offsets = (0..batches)
                        .map(|i| broadcast(i, batch_shape, &a[..a.len() - 2]) * m * k)
                        .collect();
                    let b_offsets = (0..batches)
                        .map(|i| broadcast(i, batch_shape, &b[..b.len() - 2]) * n * k)
                        .collect();
                    max_scratch = max_scratch.max(k);
                    Kernel::Matrix {
                        a: get(0)?,
                        b: get(1)?,
                        m,
                        k,
                        n,
                        batches,
                        a_offsets,
                        b_offsets,
                        transpose_a: ta,
                        transpose_b: tb,
                        packed: vec![0.0; batches * n * k],
                        constant_b: model.tensors.contains_key(&node.inputs[1]),
                        bias: if node.op == "Gemm" && node.inputs.len() > 2 {
                            Some(get(2)?)
                        } else {
                            None
                        },
                        alpha: float(attrs, "alpha", 1.0),
                        beta: float(attrs, "beta", 1.0),
                    }
                }
                "Conv" | "ConvTranspose" => {
                    let s = shape(0)?;
                    let w = &model.tensors[&node.inputs[1]];
                    if s[0] != 1 || !(3..=4).contains(&s.len()) {
                        return Err(bad("native convolution requires N=1, rank 3 or 4"));
                    }
                    let trans = node.op == "ConvTranspose";
                    let groups = integer(attrs, "group", 1) as usize;
                    let channels = out[1];
                    let ci = s[1] / groups;
                    let spatial = &s[2..];
                    let dst = &out[2..];
                    let ks = &w.dims[2..];
                    let positions = dst.iter().product::<usize>();
                    let kernel_size = ks.iter().product::<usize>();
                    let row = ci * kernel_size;
                    let params = |key: &str, default, size| {
                        attrs
                            .get(key)
                            .map(|a| a.ints.clone())
                            .unwrap_or_else(|| vec![default; size])
                    };
                    let strides = params("strides", 1, spatial.len());
                    let dilations = params("dilations", 1, spatial.len());
                    let pads = params("pads", 0, spatial.len() * 2);
                    let mut map = Vec::with_capacity(positions * row);
                    for p in 0..positions {
                        let c = coordinates(p, dst);
                        for ic in 0..ci {
                            for kp in 0..kernel_size {
                                let kc = coordinates(kp, ks);
                                let mut ix = Vec::new();
                                let mut valid = true;
                                for j in 0..spatial.len() {
                                    let v = if trans {
                                        let v = c[j] as i64 + pads[j] - kc[j] as i64 * dilations[j];
                                        valid &= v % strides[j] == 0;
                                        v / strides[j]
                                    } else {
                                        c[j] as i64 * strides[j] - pads[j]
                                            + kc[j] as i64 * dilations[j]
                                    };
                                    valid &= v >= 0 && v < spatial[j] as i64;
                                    ix.push(v.max(0) as usize);
                                }
                                map.push(if valid {
                                    ic * spatial.iter().product::<usize>() + offset(&ix, spatial)
                                } else {
                                    usize::MAX
                                });
                            }
                        }
                    }
                    let mut weights = vec![0.0; channels * row];
                    for oc in 0..channels {
                        for ic in 0..ci {
                            for kp in 0..kernel_size {
                                let wi = if trans {
                                    ((oc / (channels / groups) * ci + ic) * (channels / groups)
                                        + oc % (channels / groups))
                                        * kernel_size
                                        + kp
                                } else {
                                    (oc * ci + ic) * kernel_size + kp
                                };
                                weights[oc * row + ic * kernel_size + kp] = w.values[wi];
                            }
                        }
                    }
                    let bias = if node.inputs.len() > 2 {
                        slots[get(2)?].clone()
                    } else {
                        vec![0.0; channels]
                    };
                    max_scratch = max_scratch.max(row);
                    Kernel::Conv {
                        input: get(0)?,
                        weights,
                        bias,
                        map,
                        channels,
                        groups,
                        input_group: slots[get(0)?].len() / groups,
                        positions,
                        row,
                    }
                }
                "BatchNormalization" => {
                    // Temporal transposed convolutions are followed by a Slice
                    // selecting the newest frame. Follow those channel-preserving
                    // copies to fold BN into the original convolution.
                    let mut producer = get(0)?;
                    loop {
                        let prev = operations
                            .iter()
                            .find(|o| o.output == producer)
                            .ok_or_else(|| bad("BN is not following convolution"))?;
                        if let Kernel::Copy(map) = &prev.kernel {
                            producer = map[0].0;
                        } else {
                            break;
                        }
                    }
                    let prev = operations
                        .iter_mut()
                        .find(|o| o.output == producer)
                        .unwrap();
                    if let Kernel::Conv {
                        weights,
                        bias,
                        row,
                        channels,
                        ..
                    } = &mut prev.kernel
                    {
                        let epsilon = float(attrs, "epsilon", 1e-5);
                        for c in 0..*channels {
                            let scale = slots[get(1)?][c] / (slots[get(4)?][c] + epsilon).sqrt();
                            for w in &mut weights[c * *row..(c + 1) * *row] {
                                *w *= scale;
                            }
                            bias[c] = (bias[c] - slots[get(3)?][c]) * scale + slots[get(2)?][c];
                        }
                    } else {
                        return Err(bad("BN requires a convolution producer"));
                    }
                    Kernel::Copy((0..len).map(|i| (get(0).unwrap(), i)).collect())
                }
                "GRU" => {
                    if integer(attrs, "linear_before_reset", 0) != 1 {
                        return Err(bad("unsupported GRU reset convention"));
                    }
                    let s = shape(0)?;
                    let h = integer(attrs, "hidden_size", 0) as usize;
                    let directions = shape(1)?[0];
                    let reverse = attrs.get("direction").is_some_and(|a| a.text == "reverse");
                    Kernel::Gru {
                        inputs: [get(0)?, get(1)?, get(2)?, get(3)?, 0, get(5)?],
                        sequence: s[0],
                        batch: s[1],
                        input_size: s[2],
                        hidden: h,
                        directions,
                        reverse,
                        scratch: vec![0.0; 2 * h],
                    }
                }
                op => {
                    return Err(bad(format!(
                        "unsupported native ONNX op {op} ({})",
                        node.name
                    )))
                }
            };
            operations.push(Operation { output, kernel });
        }
        let outputs = meta.outputs.iter().map(|(n, _)| ids[n]).collect();
        let mut graph = Self {
            slots,
            operations,
            inputs,
            outputs,
            scratch: vec![0.0; max_scratch],
        };
        // Pack constant matrices once; dynamic attention matrices refresh in run().
        for op in &mut graph.operations {
            if let Kernel::Matrix {
                b,
                k,
                n,
                batches,
                b_offsets,
                transpose_b,
                packed,
                ..
            } = &mut op.kernel
            {
                pack_matrix(
                    &graph.slots[*b],
                    packed,
                    *k,
                    *n,
                    *batches,
                    b_offsets,
                    *transpose_b,
                );
            }
        }
        Ok(graph)
    }

    pub fn input_mut(&mut self, i: usize) -> &mut [f32] {
        &mut self.slots[self.inputs[i]]
    }
    pub fn output(&self, i: usize) -> &[f32] {
        &self.slots[self.outputs[i]]
    }

    pub fn run(&mut self) {
        for op in &mut self.operations {
            let (ins, outs) = self.slots.split_at_mut(op.output);
            let out = &mut outs[0];
            match &mut op.kernel {
                Kernel::Copy(map) => {
                    for (o, &(s, i)) in out.iter_mut().zip(map.iter()) {
                        *o = ins[s][i];
                    }
                }
                Kernel::Element {
                    kind,
                    inputs,
                    map,
                    min,
                    max,
                } => {
                    for (o, ix) in out.iter_mut().zip(map.iter()) {
                        let a = ins[inputs[0]][ix[0]];
                        let b = ins[inputs[1]][ix[1]];
                        *o = match kind {
                            Element::Add => a + b,
                            Element::Sub => a - b,
                            Element::Mul => a * b,
                            Element::Div => a / b,
                            Element::Pow => a.powf(b),
                            Element::Greater => {
                                if a > b {
                                    1.0
                                } else {
                                    0.0
                                }
                            }
                            Element::Where => {
                                if a != 0.0 {
                                    b
                                } else {
                                    ins[inputs[2]][ix[2]]
                                }
                            }
                            Element::Sigmoid => sigmoid(a),
                            Element::Sqrt => a.sqrt(),
                            Element::Log => a.ln(),
                            Element::Clip => a.clamp(*min, *max),
                        };
                    }
                }
                Kernel::Reduce {
                    input,
                    map,
                    kind,
                    count,
                } => {
                    out.fill(0.0);
                    for (&v, &i) in ins[*input].iter().zip(map.iter()) {
                        out[i] += if matches!(kind, Reduction::L2) {
                            v * v
                        } else {
                            v
                        };
                    }
                    for o in out {
                        match kind {
                            Reduction::Mean => *o /= *count as f32,
                            Reduction::L2 => *o = o.sqrt(),
                            _ => {}
                        }
                    }
                }
                Kernel::Softmax {
                    input,
                    outer,
                    width,
                    inner,
                } => {
                    let a = &ins[*input];
                    for b in 0..*outer {
                        for j in 0..*inner {
                            let base = b * *width * *inner + j;
                            let max = (0..*width)
                                .map(|i| a[base + i * *inner])
                                .fold(f32::NEG_INFINITY, f32::max);
                            let mut sum = 0.0;
                            for i in 0..*width {
                                let ix = base + i * *inner;
                                out[ix] = (a[ix] - max).exp();
                                sum += out[ix];
                            }
                            for i in 0..*width {
                                out[base + i * *inner] /= sum;
                            }
                        }
                    }
                }
                Kernel::Matrix {
                    a,
                    b,
                    m,
                    k,
                    n,
                    batches,
                    a_offsets,
                    b_offsets,
                    transpose_a,
                    transpose_b,
                    packed,
                    constant_b,
                    bias,
                    alpha,
                    beta,
                } => {
                    if !*constant_b {
                        pack_matrix(&ins[*b], packed, *k, *n, *batches, b_offsets, *transpose_b);
                    }
                    for batch in 0..*batches {
                        for i in 0..*m {
                            let row = if *transpose_a {
                                for j in 0..*k {
                                    self.scratch[j] = ins[*a][a_offsets[batch] + j * *m + i];
                                }
                                &self.scratch[..*k]
                            } else {
                                &ins[*a][a_offsets[batch] + i * *k..a_offsets[batch] + (i + 1) * *k]
                            };
                            for j in 0..*n {
                                let p = (batch * *n + j) * *k;
                                out[(batch * *m + i) * *n + j] = *alpha
                                    * dot(row, &packed[p..p + *k])
                                    + bias.map_or(0.0, |b| *beta * ins[b][j]);
                            }
                        }
                    }
                }
                Kernel::Conv {
                    input,
                    weights,
                    bias,
                    map,
                    channels,
                    groups,
                    input_group,
                    positions,
                    row,
                } => {
                    for g in 0..*groups {
                        for p in 0..*positions {
                            for (v, &ix) in self.scratch[..*row]
                                .iter_mut()
                                .zip(&map[p * *row..(p + 1) * *row])
                            {
                                *v = if ix == usize::MAX {
                                    0.0
                                } else {
                                    ins[*input][g * *input_group + ix]
                                };
                            }
                            for c in g * (*channels / *groups)..(g + 1) * (*channels / *groups) {
                                out[c * *positions + p] =
                                    dot(&self.scratch[..*row], &weights[c * *row..(c + 1) * *row])
                                        + bias[c];
                            }
                        }
                    }
                }
                Kernel::Gru {
                    inputs,
                    sequence,
                    batch,
                    input_size,
                    hidden,
                    directions,
                    reverse,
                    scratch,
                } => {
                    let (ys, hs) = outs.split_at_mut(1);
                    let y = &mut ys[0];
                    let state = &mut hs[0];
                    state.copy_from_slice(&ins[inputs[5]]);
                    let h = *hidden;
                    let xdim = *input_size;
                    for direction in 0..*directions {
                        for step in 0..*sequence {
                            let t = if *reverse || direction == 1 {
                                *sequence - 1 - step
                            } else {
                                step
                            };
                            for b in 0..*batch {
                                let old = &state[(direction * *batch + b) * h
                                    ..(direction * *batch + b + 1) * h];
                                let x = &ins[inputs[0]]
                                    [(t * *batch + b) * xdim..(t * *batch + b + 1) * xdim];
                                for j in 0..h {
                                    let gate = |g: usize| {
                                        let wr = (direction * 3 * h + g * h + j) * xdim;
                                        let rr = (direction * 3 * h + g * h + j) * h;
                                        let bi = direction * 6 * h + g * h + j;
                                        dot(x, &ins[inputs[1]][wr..wr + xdim])
                                            + ins[inputs[3]][bi]
                                            + dot(old, &ins[inputs[2]][rr..rr + h])
                                            + ins[inputs[3]][bi + 3 * h]
                                    };
                                    let z = sigmoid(gate(0));
                                    let r = sigmoid(gate(1));
                                    let wr = (direction * 3 * h + 2 * h + j) * xdim;
                                    let rr = (direction * 3 * h + 2 * h + j) * h;
                                    let bi = direction * 6 * h + 2 * h + j;
                                    let candidate = (dot(x, &ins[inputs[1]][wr..wr + xdim])
                                        + ins[inputs[3]][bi]
                                        + r * (dot(old, &ins[inputs[2]][rr..rr + h])
                                            + ins[inputs[3]][bi + 3 * h]))
                                        .tanh();
                                    scratch[j] = (1.0 - z) * candidate + z * old[j];
                                }
                                state[(direction * *batch + b) * h
                                    ..(direction * *batch + b + 1) * h]
                                    .copy_from_slice(&scratch[..h]);
                                y[((t * *directions + direction) * *batch + b) * h
                                    ..((t * *directions + direction) * *batch + b + 1) * h]
                                    .copy_from_slice(&scratch[..h]);
                            }
                        }
                    }
                }
            }
        }
    }

    pub fn advance_caches(&mut self) {
        for i in 1..self.inputs.len() {
            let src = self.outputs[i];
            let dst = self.inputs[i];
            let (before, after) = self.slots.split_at_mut(src);
            before[dst].copy_from_slice(&after[0]);
        }
    }
}

fn pack_matrix(
    b: &[f32],
    packed: &mut [f32],
    k: usize,
    n: usize,
    batches: usize,
    offsets: &[usize],
    transpose: bool,
) {
    for batch in 0..batches {
        for j in 0..n {
            for i in 0..k {
                packed[(batch * n + j) * k + i] =
                    b[offsets[batch] + if transpose { j * k + i } else { i * n + j }];
            }
        }
    }
}

#[inline]
fn sigmoid(x: f32) -> f32 {
    1.0 / (1.0 + (-x).exp())
}

#[inline]
fn dot(a: &[f32], b: &[f32]) -> f32 {
    debug_assert_eq!(a.len(), b.len());
    #[cfg(target_arch = "aarch64")]
    {
        use std::arch::aarch64::*;
        // SAFETY: Advanced SIMD is mandatory on AArch64; both slices bound every load.
        unsafe {
            let mut sum = vdupq_n_f32(0.0);
            let mut i = 0;
            while i + 4 <= a.len() {
                sum = vfmaq_f32(
                    sum,
                    vld1q_f32(a.as_ptr().add(i)),
                    vld1q_f32(b.as_ptr().add(i)),
                );
                i += 4;
            }
            let mut result = vaddvq_f32(sum);
            for (&a, &b) in a[i..].iter().zip(&b[i..]) {
                result += a * b;
            }
            result
        }
    }
    #[cfg(target_arch = "x86_64")]
    {
        use std::arch::x86_64::*;
        // SAFETY: SSE2 is the x86-64 baseline; unaligned loads cover complete chunks only.
        unsafe {
            let mut sum = _mm_setzero_ps();
            let mut i = 0;
            while i + 4 <= a.len() {
                sum = _mm_add_ps(
                    sum,
                    _mm_mul_ps(
                        _mm_loadu_ps(a.as_ptr().add(i)),
                        _mm_loadu_ps(b.as_ptr().add(i)),
                    ),
                );
                i += 4;
            }
            let mut lanes = [0.0; 4];
            _mm_storeu_ps(lanes.as_mut_ptr(), sum);
            let mut result = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
            for (&a, &b) in a[i..].iter().zip(&b[i..]) {
                result += a * b;
            }
            result
        }
    }
    #[cfg(not(any(target_arch = "aarch64", target_arch = "x86_64")))]
    {
        a.iter().zip(b).map(|(&a, &b)| a * b).sum()
    }
}
