# Módulo 3 — Texture Cache (Nativo)

## Objetivo
Stream de texturas guest→host sem tiling de EDRAM.

## Tarefas
- [x] Interface NativeTextureCache criada (invalidação por endereço pendente de implementação).
- [x] Upload via staging buffer → imagem host (NativeTextureCache::Upload).
- [x] Mipmaps e formatos (BCn, etc.) (NativeTextureCache::Upload com mip_levels e block size).
- [x] Evicção por memória (LRU por budget, NativeTextureCache).

## Dependências
- Módulo 1.

## Critério de aceite
- Textura aparece corretamente em um draw nativo.
PY