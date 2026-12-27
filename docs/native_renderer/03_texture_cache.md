# Módulo 3 — Texture Cache (Nativo)

## Objetivo
Stream de texturas guest→host sem tiling de EDRAM.

## Tarefas
- [ ] Reusar lógica de cache do SDK (invalidação por endereço).
- [ ] Upload via staging buffer → imagem host.
- [ ] Mipmaps e formatos (BCn, etc.).
- [ ] Evicção por memória.

## Dependências
- Módulo 1.

## Critério de aceite
- Textura aparece corretamente em um draw nativo.
PY