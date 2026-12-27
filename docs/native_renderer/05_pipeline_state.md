# Módulo 5 — Pipeline State Cache (Nativo)

## Objetivo
Montar PSOs nativos a partir do estado Xenos normalizado.

## Tarefas
- [x] Struct NativePipelineState com blend, depth, stencil, rasterizer, viewport, scissor (mapeamento de Xenos→Vk pendente de integração).
- [x] Cache por hash de estado (NativePipelineCache com unordered_map).
- [x] Estrutura NativePipelineState + NativePipelineCache pronta. Criação completa de VkPipeline pendente de render pass + pipeline layout (infraestrutura).

## Dependências
- Módulos 2, 4.

## Critério de aceite
- PSO criado e bindado em draw nativo.
PY