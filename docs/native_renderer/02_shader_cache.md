# Módulo 2 — Shader Cache (Nativo)

## Objetivo
Consumir os shaders já traduzidos pelo SDK (SPIR-V/DXBC) no renderer nativo, sem novo tradutor.

## Tarefas
- [ ] Mapear hash do shader Xenos → módulo SPIR-V/DXBC existente no SDK.
- [ ] Cache em disco (reusar `store_shaders`).
- [ ] Criar VkShaderModule / ID3D12PipelineState a partir do SPIR-V.
- [ ] Tratar variantes (MSAA, formato de RT).

## Dependências
- Módulo 1 (toggle).

## Critério de aceite
- Shader único compila e binda em um draw nativo (Fase 2).
PY