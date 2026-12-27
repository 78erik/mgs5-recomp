# Módulo 4 — Render Targets (Nativo)

## Objetivo
RTs nativos (cor + depth) sem emulação de EDRAM tiles.

## Tarefas
- [x] Criar VkImage para cor e depth (NativeRenderTargetManager::CreateColor/CreateDepth).
- [x] MSAA nativo do host (VkSampleCountFlagBits param).
- [x] Resolve = copy/blit nativo (NativeRenderTargetManager::Resolve).
- [ ] Eliminar transfers de ownership, dump, host depth store (pendente de integração).

## Dependências
- Módulo 1, 2.

## Critério de aceite
- RT nativo renderiza um frame completo sem crash.
PY