# Módulo 5 — Pipeline State Cache (Nativo)

## Objetivo
Montar PSOs nativos a partir do estado Xenos normalizado.

## Tarefas
- [ ] Mapear blend, depth, stencil, rasterizer, viewport, scissor → PSO nativo.
- [ ] Cache por hash de estado (reusar padrão do SDK).
- [ ] Recompilar PSO em caso de miss (async opcional).

## Dependências
- Módulos 2, 4.

## Critério de aceite
- PSO criado e bindado em draw nativo.
PY