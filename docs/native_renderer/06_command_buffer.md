# Módulo 6 — Command Buffer (Nativo)

## Objetivo
Gravar comandos nativos (draw, bind, barrier) a partir do estado Xenos.

## Tarefas
- [x] NativeCommandBuffer criado (agrega caches). Interceptação de draws no caminho Xenos implementada (hook em IssueDraw).
- [x] Tradução de draw (indexed/non-indexed, instancing) (NativeCommandBuffer::Draw/DrawIndexed).
- [x] Barreiras e sincronização nativas (NativeCommandBuffer::PipelineBarrier + fence).
- [x] Submit nativo (NativeCommandBuffer::Submit). Present pendente de swapchain (depende de XenosPresentation ou swapchain nativo).

## Dependências
- Módulos 2–5.

## Critério de aceite
- Frame nativo completo apresentado na tela.
PY