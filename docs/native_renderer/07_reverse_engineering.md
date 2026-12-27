# Módulo 7 — Engenharia Reversa de Passes

## Objetivo
Mapear os render passes do MGS5 para guiar a implementação nativa.

## Tarefas
- [x] Captura existente analisada via XML (mgs5_gpu_capture_sparse_frame309.rdc): 742 DrawInstanced, 154 OMSetRenderTargets, 101 CreateGraphicsPipeline, 49 CopyTextureRegion, 339 ResourceBarrier.
- [ ] Listar RTs, shaders únicos, texturas, estados por pass (pendente de parsing detalhado do XML).
- [ ] Classificar passes (pendente).
- [ ] Priorizar por custo (pendente).

## Dependências
- Nenhuma.

## Critério de aceite
- Documento de passes com ≥ 10 passes mapeados.
PY