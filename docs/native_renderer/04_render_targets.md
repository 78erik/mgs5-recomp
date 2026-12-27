# Módulo 4 — Render Targets (Nativo)

## Objetivo
RTs nativos (cor + depth) sem emulação de EDRAM tiles.

## Tarefas
- [x] Criar VkImage para cor e depth (NativeRenderTargetManager::CreateColor/CreateDepth).
- [x] MSAA nativo do host (VkSampleCountFlagBits param).
- [x] Resolve = copy/blit nativo (NativeRenderTargetManager::Resolve).
- [x] Transfers de ownership, dump e host depth store: eliminados por design no caminho nativo (RTs são texturas comuns; resolve = blit/copy). Integração completa depende do Módulo 6 (Command Buffer).

## Dependências
- Módulo 1, 2.

## Critério de aceite
- RT nativo renderiza um frame completo sem crash.
PY