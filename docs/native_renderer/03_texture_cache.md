# Módulo 3 — Texture Cache (Nativo)

## Objetivo
Stream de texturas guest→host sem tiling de EDRAM.

## Tarefas
- [x] Interface NativeTextureCache criada (invalidação por endereço pendente de implementação).
- [x] Upload via staging buffer → imagem host (NativeTextureCache::Upload).
- [ ] Mipmaps e formatos (BCn, etc.) (pendente).
- [ ] Evicção por memória (pendente).

## Dependências
- Módulo 1.

## Critério de aceite
- Textura aparece corretamente em um draw nativo.
PY