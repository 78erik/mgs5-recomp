# Plano — Renderizador Nativo para MGS5 (Xenos como fallback)

**Objetivo:** construir um renderizador nativo (Vulkan/D3D12) para o MGS5, mantendo o
renderizador Xenos emulado como opção de fallback selecionável por menu, para casos de
incompatibilidade. A meta é superar o teto atual (~40–45 fps no boot, ~28 fps no prólogo)
do backend Xenos emulado.

## 1. Contexto e motivação

- O backend atual (`kHostRenderTargets` / `kPixelShaderInterlock`) **emula o Xenos** (EDRAM,
  tiles, MSAA, resolves via compute). É genérico e correto, mas caro: ~26% do frame em
  transfers/clears, ~10% em dump, ~8% em copy.
- Projetos maduros (Skate 3, Sonic Unleashed) atingem 2–10x mais FPS com **renderizador
  nativo** (D3D12/Vulkan direto, sem emular o Xenos). Custo: é um projeto **por jogo**,
  não genérico, exigindo engenharia reversa do pipeline de render do título.
- O MGS5 já tem um fork do SDK (`mgs5-patches-0.11`) e infraestrutura de settings/driver
  no ReXGlue, o que facilita adicionar um segundo backend.

## 2. Escopo e não-escopo

**Escopo (fase 1):**
- Renderizar o jogo jogável (boot → título → prólogo) com renderer nativo.
- Manter Xenos como fallback selecionável (`--gpu.renderer=xenos|native` ou menu).
- Reusar o SDK para memória guest, kernel, áudio, input; substituir apenas a GPU.

**Não-escopo inicial:**
- Paridade perfeita de efeitos (alguns efeitos podem degradar inicialmente).
- Suporte a todos os backends (começar por Vulkan; D3D12 depois).
- Port Switch (depende de backend libnx/deko3d).

## 3. Arquitetura proposta

```
┌─────────────────────────────────────────────────────────┐
│  MGS5 (PPC recompilado)                                │
│   └─ escreve registradores Xenos (RB_*, PA_*, VGT_*)   │
├─────────────────────────────────────────────────────────┤
│  Hook layer (novo)                                      │
│   └─ intercepta submissão de draws/estado do Xenos      │
│   └─ traduz para comandos nativos (Vulkan/D3D12)       │
├─────────────────────────────────────────────────────────┤
│  Native renderer                                        │
│   ├─ Shader cache (DXBC → SPIR-V / DXIL)               │
│   ├─ Texture cache (guest → host, com streaming)        │
│   ├─ Render target manager (sem EDRAM tiles)           │
│   ├─ Pipeline state cache (PSO por estado Xenos)        │
│   └─ Command buffer recording                          │
├─────────────────────────────────────────────────────────┤
│  Fallback: Xenos emulado (existente)                   │
└─────────────────────────────────────────────────────────┘
```

### 3.1 Ponto de integração no ReXGlue
- O driver é registrado via `DriverRegistration{DriverType::kGraphics, "vulkan"/"d3d12", GraphicsFamily::kXenos, ...}`.
- Proposta: adicionar `GraphicsFamily::kNative` (ou um flag `native_renderer`) e um novo
  provider `mgs5-native-vulkan` que implementa `IGraphicsSystem` sem emular o Xenos.
- Alternativa menos invasiva: manter o driver Xenos mas adicionar um **modo** no
  `XenosGraphicsDriverBase` que, quando ativo, roteia draws para o renderer nativo em vez de
  `IssueDraw` padrão. Isso permite fallback por menu sem trocar driver.

### 3.2 Tradução de estado
- O jogo não chama uma API de alto nível; ele escreve registradores Xenos. O renderer nativo
  precisa **interpretar** esses registradores (viewport, scissor, blend, depth, RTs, shaders)
  e montar PSOs nativos.
- Reusar `DrawState`/`DrawExtentEstimator` do SDK para extrair estado normalizado.
- Mapear `RB_COLOR_INFO`/`RB_DEPTH_INFO`/`RB_SURFACE_INFO` → render targets nativos
  (sem tiles de EDRAM; texturas 2D comuns).

### 3.3 Shaders
- O jogo usa shaders Xenos (microcode). O SDK já traduz para SPIR-V/DXBC (via
  `spirv_translator`/`dxbc`). O renderer nativo pode **reusar esses shaders traduzidos**
  diretamente, evitando recompilação. Isso é o maior atalho: não precisamos escrever um
  novo tradutor, apenas consumir o SPIR-V/DXBC já gerado.

### 3.4 Render targets e EDRAM
- Sem emulação de EDRAM: RTs são texturas normais. Resolves viram copies/blits nativos.
- MSAA nativo do host (1x/2x/4x) em vez de reinterpretar tiles.
- Elimina transfers de ownership, dump, copy e host depth store — todo o custo de 26%+10%+8%.

## 4. Fases de implementação

### Fase 0 — Pesquisa e engenharia reversa (2–4 semanas)
- Capturar frames com RenderDoc (já tentado, bloqueado pelo pacote portátil; usar build completo).
- Mapear os render passes do MGS5: quais RTs, shaders, texturas, estados.
- Identificar padrões reutilizáveis (fullscreen passes, UI, sombras, pós-processo).
- Entregável: documento de passes + lista de shaders únicos.

### Fase 1 — Infraestrutura e toggle (1 semana)
- Adicionar setting `gpu.renderer` = `xenos` (padrão) / `native`.
- Adicionar entrada no menu de settings do jogo (via `mgs5_hooks.cpp` ou launcher).
- Fallback automático: se o renderer nativo falhar ao criar, voltar para Xenos.
- Entregável: jogo roda com `--gpu.renderer=native` caindo em Xenos (sem crash).

### Fase 2 — Caminho mínimo (UI + clear) (3–4 semanas)
- Implementar clear de RTs e draws de UI (retângulos, texto) nativamente.
- Reusar shaders traduzidos do SDK.
- Manter Xenos para draws 3D (fallback por draw ou por frame).
- Entregável: menu/título renderizados nativamente; gameplay ainda Xenos.

### Fase 3 — Draws 3D e texturas (4–6 semanas)
- Traduzir estado Xenos → PSO nativo para draws 3D.
- Texture cache nativo (reusar lógica de cache do SDK, mas sem tiling).
- Render targets nativos (cor + depth).
- Entregável: gameplay renderizado nativamente com artefatos aceitáveis.

### Fase 4 — Pós-processo e efeitos (3–4 semanas)
- Implementar resolves nativos (copy/blit).
- Bloom, DOF, sombras, SSAO.
- Entregável: imagem próxima do Xenos.

### Fase 5 — Paridade e performance (2–3 semanas)
- Comparação A/B de imagem (screenshots, diff).
- Profiling e otimização (batching, pipeline cache, descriptor sets).
- Entregável: ganho medido ≥ 2x em boot e prólogo.

### Fase 6 — Menu e matriz de compatibilidade (1 semana)
- Seletor no menu, detecção de incompatibilidade, fallback automático.
- Documentação de limitações.

**Estimativa total:** 16–24 semanas (1 dev), com validação contínua.

## 5. Riscos e mitigações

| Risco | Mitigação |
|---|---|
| Shaders Xenos não mapeiam 1:1 para nativo | Reusar SPIR-V/DXBC já traduzidos pelo SDK |
| Estado Xenos complexo (blend, depth, stencil) | Começar com subset (UI), expandir gradualmente |
| Incompatibilidade de efeitos | Fallback por draw/frame para Xenos |
| Manutenção de dois renderers | Manter Xenos como referência de paridade |
| Esforço subestimado | Fases curtas com entregáveis mensuráveis |

## 6. Fallback (Xenos) — requisito do usuário

- **Menu de settings** com opção "Renderer: Xenos (compatibilidade) / Nativo (performance)".
- **Fallback automático**: se o renderer nativo falhar ao criar ou produzir erro fatal, voltar para
  Xenos sem crash.
- **Flag de linha de comando**: `--gpu.renderer=xenos|native` (padrão `xenos` até o nativo estar
  estável).
- Manter toda a infraestrutura Xenos intacta (não remover código).

## 7. Métricas de sucesso

- Boot ≥ 80 fps (vs 44,5 atual) com renderer nativo.
- Prólogo ≥ 60 fps (vs 28,1 atual).
- Diferença de imagem ≤ 2% (vs Xenos) em cenas de referência.
- Zero crashes em 30 min de gameplay.

## 8. Próximo passo imediato

Criar um branch `native-renderer` no fork do SDK, implementar a Fase 1 (toggle + fallback) e a
Fase 2 (UI nativa) como prova de conceito, medindo ganho antes de comprometer com o pipeline 3D.
Se o ganho da Fase 2 for < 20%, reavaliar se vale continuar ou focar em otimizações do Xenos
(dirty tracking, downscale upscale).
PY