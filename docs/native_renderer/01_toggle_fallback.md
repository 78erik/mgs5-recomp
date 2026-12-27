# Módulo 1 — Toggle & Fallback

## Objetivo
Permitir selecionar o renderizador (Xenos vs Nativo) por flag/menu, com fallback automático.

## Tarefas
- [x] Setting `gpu.xenos.native_renderer` (bool, default false) no SDK.
- [ ] Adicionar `gpu.renderer` (enum: xenos/native) para menu futuro.
- [ ] Hook no `XenosGraphicsDriverBase`/provider para instanciar renderer nativo quando ativo.
- [ ] Fallback: se falhar ao criar, logar e usar Xenos.
- [ ] Flag CLI `--gpu.renderer=xenos|native`.

## Dependências
- Nenhuma (infraestrutura).

## Critério de aceite
- `--gpu.xenos.native_renderer=true` não crasha; cai em Xenos com log claro.
PY