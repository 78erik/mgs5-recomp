# Módulo 4 — Render Targets (Nativo)

## Objetivo
RTs nativos (cor + depth) sem emulação de EDRAM tiles.

## Tarefas
- [ ] Criar VkImage/ID3D12Resource para cor e depth a partir de RB_COLOR_INFO/RB_DEPTH_INFO.
- [ ] MSAA nativo do host (1x/2x/4x).
- [ ] Resolve = copy/blit nativo (sem compute de EDRAM).
- [ ] Eliminar transfers de ownership, dump, host depth store.

## Dependências
- Módulo 1, 2.

## Critério de aceite
- RT nativo renderiza um frame completo sem crash.
PY