# Módulo 1 — Toggle & Fallback

## Objetivo
Permitir selecionar o renderizador (Xenos vs Nativo) por flag/menu, com fallback automático.

## Tarefas
- [x] Setting `gpu.xenos.native_renderer` (bool, default false) no SDK.
- [x] Adicionar `gpu.renderer` (enum: xenos/native) para menu futuro.
- [x] Hook no `XenosGraphicsDriverBase` para detectar renderer nativo quando ativo.
- [x] Fallback: logar e usar Xenos (nativo ainda nao implementado).
- [x] Flag CLI `--gpu.xenos.renderer=xenos|native` (settings sao CLI-accessiveis).

## Dependências
- Nenhuma (infraestrutura).

## Critério de aceite
- `--gpu.xenos.native_renderer=true` não crasha; cai em Xenos com log claro.
PY