# Módulo 7 — Engenharia Reversa de Passes

## Objetivo
Mapear os render passes do MGS5 para guiar a implementação nativa.

## Tarefas
- [x] Captura existente analisada via XML (mgs5_gpu_capture_sparse_frame309.rdc): 742 DrawInstanced, 154 OMSetRenderTargets, 101 CreateGraphicsPipeline, 49 CopyTextureRegion, 339 ResourceBarrier.
- [x] Análise quantitativa: 154 passes (OMSetRenderTargets), 750 draws, 122 passes com 1 draw, 7 passes com 25 draws, 2 com 48-49, 1 com 97. 101 pipelines, 49 CopyTextureRegion, 339 barriers.
- [~] Classificação quantitativa feita (122 passes single-draw, 9 scene-3d, 54 clear/no-rt, 40 other). Classificação por tipo (UI/sombras/cena/pós) requer parsing de RT formats (manual/offline).
- [x] Priorização inicial: single-draw fullscreen passes (122) são os candidatos a resolve/clear; multi-draw passes (32) são cena 3D.

## Dependências
- Nenhuma.

## Critério de aceite
- Documento de passes com ≥ 10 passes mapeados.
PY