//! Dump the exact pinned graph and initializer dimensions without ONNX runtimes.
#[path = "../src/gtcrn_onnx.rs"]
mod gtcrn_onnx;
use gtcrn_onnx::{fields, Model, Value};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = std::env::args().nth(1).ok_or("pass an ONNX path")?;
    let bytes = std::fs::read(path)?;
    let model = Model::parse(&bytes)?;
    let mut counts = std::collections::BTreeMap::new();
    for node in &model.nodes {
        *counts.entry(node.op.as_str()).or_insert(0_usize) += 1;
    }
    println!("NODES {} {counts:?}", model.nodes.len());
    println!(
        "FLOAT_INITIALIZER_ELEMENTS {} (includes ERB banks and BN statistics)",
        model
            .tensors
            .values()
            .map(|t| t.values.len())
            .sum::<usize>()
    );
    let mut tensors: Vec<_> = model.tensors.iter().collect();
    tensors.sort_by_key(|(name, _)| *name);
    for (name, tensor) in tensors {
        println!(
            "WEIGHT {name} {:?} elements={}",
            tensor.dims,
            tensor.values.len()
        );
    }
    for node in &model.nodes {
        println!(
            "{} {} {:?} -> {:?}",
            node.name, node.op, node.inputs, node.outputs
        );
    }
    let graph = fields(&bytes)?
        .into_iter()
        .find(|(id, _)| *id == 7)
        .ok_or("no graph")?
        .1
        .bytes()?;
    for (id, value) in fields(graph)? {
        if (11..=13).contains(&id) {
            let info = fields(value.bytes()?)?;
            let name = info
                .iter()
                .find(|(id, _)| *id == 1)
                .ok_or("no value name")?
                .1
                .text()?;
            let ty = info
                .iter()
                .find(|(id, _)| *id == 2)
                .ok_or("no value type")?
                .1
                .bytes()?;
            let tensor = fields(ty)?
                .into_iter()
                .find(|(id, _)| *id == 1)
                .ok_or("not tensor")?
                .1
                .bytes()?;
            let shape = fields(tensor)?
                .into_iter()
                .find(|(id, _)| *id == 2)
                .ok_or("no shape")?
                .1
                .bytes()?;
            let mut dims = Vec::new();
            for (_, dim) in fields(shape)? {
                let dim = fields(dim.bytes()?)?;
                let (_, value) = dim.first().ok_or("empty dimension")?;
                dims.push(match *value {
                    Value::Int(n) => n.to_string(),
                    Value::Bytes(_) => value.text()?.to_owned(),
                });
            }
            println!("SHAPE {name} [{}]", dims.join(","));
        }
        if id != 1 {
            continue;
        }
        let node = fields(value.bytes()?)?;
        let name = node
            .iter()
            .find(|(id, _)| *id == 3)
            .ok_or("no name")?
            .1
            .text()?;
        for (id, value) in node {
            if id != 5 {
                continue;
            }
            let attr = fields(value.bytes()?)?;
            let key = attr
                .iter()
                .find(|(id, _)| *id == 1)
                .ok_or("no attr name")?
                .1
                .text()?;
            print!("ATTR {name} {key}");
            for (id, value) in attr {
                if id == 1 {
                    continue;
                }
                match value {
                    Value::Int(i) => print!(" {id}:{i}"),
                    Value::Bytes(b) => print!(" {id}:{b:?}"),
                }
            }
            println!();
        }
    }
    Ok(())
}
