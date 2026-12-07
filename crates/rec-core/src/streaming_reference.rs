//! Host-only tract reference for native FastEnhancer / UL-UNAS parity.
use crate::config::DenoiserBackend;
use crate::native_audio::{artifact, Audio, Spectrum};
use crate::native_graph::Metadata;
use crate::{Error, Result};
use std::path::Path;
use tract_onnx::prelude::*;

fn bad(error: impl std::fmt::Display) -> Error {
    Error::Denoiser(format!("{error:#}"))
}

struct TractSpectrum {
    plan: TypedRunnableModel<TypedModel>,
    shapes: Vec<Vec<usize>>,
    caches: Vec<TValue>,
}
impl Spectrum for TractSpectrum {
    fn process_spectrum(&mut self, spectrum: &mut [f32]) -> Result<()> {
        let mut inputs = tvec![Tensor::from_shape(&self.shapes[0], spectrum)
            .map_err(bad)?
            .into_tvalue()];
        inputs.extend(self.caches.iter().cloned());
        let outputs = self.plan.run(inputs).map_err(bad)?;
        spectrum.copy_from_slice(outputs[0].as_slice::<f32>().map_err(bad)?);
        self.caches = outputs.iter().skip(1).cloned().collect();
        Ok(())
    }
    fn cache(&self, index: usize) -> &[f32] {
        self.caches[index].as_slice::<f32>().unwrap()
    }
}

/// Independent ONNX operator execution, with the same official audio framing.
pub struct StreamingReference {
    audio: Audio<TractSpectrum>,
}
impl StreamingReference {
    /// Load the same SHA-pinned artifact through tract, never the native kernels.
    pub fn load(backend: DenoiserBackend, cache: &Path) -> Result<Self> {
        let (a, path) = artifact(backend, cache)?;
        let meta = Metadata::parse(&std::fs::read(&path)?)?;
        let input_names: Vec<_> = meta.inputs.iter().map(|(n, _)| n.as_str()).collect();
        let output_names: Vec<_> = meta.outputs.iter().map(|(n, _)| n.as_str()).collect();
        let framework = tract_onnx::onnx();
        let mut proto = framework.proto_model_for_path(&path).map_err(bad)?;
        // tract 0.21.4 incorrectly requires Pad's optional constant_value.
        // Materialize the ONNX-defined default zero in memory only; the pinned
        // artifact and all numerical operators/weights stay unchanged.
        let graph = proto
            .graph
            .as_mut()
            .ok_or_else(|| bad("missing ONNX graph"))?;
        graph.initializer.push(tract_onnx::pb::TensorProto {
            name: "__native_reference_pad_zero".into(),
            data_type: 1,
            float_data: vec![0.0],
            ..Default::default()
        });
        for node in &mut graph.node {
            if node.op_type == "Pad" && (node.input.len() < 3 || node.input[2].is_empty()) {
                node.input.resize(3, String::new());
                node.input[2] = "__native_reference_pad_zero".into();
            }
        }
        let mut model = framework
            .model_for_proto_model(&proto)
            .map_err(bad)?
            .with_input_names(input_names)
            .map_err(bad)?
            .with_output_names(output_names)
            .map_err(bad)?;
        for (i, (_, shape)) in meta.inputs.iter().enumerate() {
            model = model
                .with_input_fact(i, f32::fact(shape).into())
                .map_err(bad)?;
        }
        let plan = model
            .into_optimized()
            .map_err(bad)?
            .into_runnable()
            .map_err(bad)?;
        let shapes: Vec<_> = meta.inputs.into_iter().map(|(_, s)| s).collect();
        let caches = shapes
            .iter()
            .skip(1)
            .map(|s| Tensor::zero::<f32>(s).map(|t| t.into_tvalue()).map_err(bad))
            .collect::<Result<_>>()?;
        Ok(Self {
            audio: Audio::new(
                TractSpectrum {
                    plan,
                    shapes,
                    caches,
                },
                &a,
            ),
        })
    }
    /// Reference streaming audio hop (allocations are permitted in tract).
    pub fn process_frame(&mut self, input: &[f32], output: &mut [f32]) -> Result<()> {
        self.audio.process_frame(input, output)
    }
    /// Reference spectral hop.
    pub fn process_spectrum(&mut self, spectrum: &mut [f32]) -> Result<()> {
        self.audio.engine.process_spectrum(spectrum)
    }
    /// Most recent recurrent cache, used to check streaming state parity too.
    pub fn cache(&self, index: usize) -> &[f32] {
        self.audio.engine.cache(index)
    }
}
