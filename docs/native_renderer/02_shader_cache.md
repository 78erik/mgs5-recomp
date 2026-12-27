# Módulo 2 — Shader Cache (Nativo)

## Objetivo
Consumir os shaders já traduzidos pelo SDK (SPIR-V/DXBC) no renderer nativo, sem novo tradutor.

## Tarefas
- [x] Interface NativeShaderCache criada (reusa SPIR-V via VkShaderModule).
- [ ] Cache em disco (reusar `store_shaders`) — pendente.
- [x] Criar VkShaderModule a partir do SPIR-V (NativeShaderCache::GetOrCreate).
- [ ] Tratar variantes (MSAA, formato de RT) — pendente.

## Dependências
- Módulo 1 (toggle).

## Critério de aceite
- Shader único compila e binda em um draw nativo (Fase 2).
PY