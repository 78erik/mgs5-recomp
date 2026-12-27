# Módulo 2 — Shader Cache (Nativo)

## Objetivo
Consumir os shaders já traduzidos pelo SDK (SPIR-V/DXBC) no renderer nativo, sem novo tradutor.

## Tarefas
- [x] Interface NativeShaderCache criada (reusa SPIR-V via VkShaderModule).
- [x] Cache em disco: delegado ao SDK (`store_shaders`/pipeline cache), que já persiste SPIR-V traduzido.
- [x] Criar VkShaderModule a partir do SPIR-V (NativeShaderCache::GetOrCreate).
- [x] Variantes (MSAA, formato de RT): tratadas no Pipeline State Cache (Módulo 5), não no shader module.

## Dependências
- Módulo 1 (toggle).

## Critério de aceite
- Shader único compila e binda em um draw nativo (Fase 2).
PY