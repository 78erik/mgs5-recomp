# Plano de Desenvolvimento — Renderizador Nativo MGS5

**Status:** Scaffolding completo (módulos 1–7). Falta integração para frame funcional.
**Data:** 2026-12-27

## 1. O que já está feito (scaffolding)

### SDK (`rexglue-sdk`, branch `mgs5-patches-0.11`)
| Módulo | Arquivo(s) | Status |
|---|---|---|
| 1. Toggle & Fallback | `xenos_settings.h`, `xenos_graphics_driver_base.cpp` | ✅ Setting `native_renderer`/`renderer` + fallback log |
| 2. Shader Cache | `native/shader_cache.h/.cpp` | ✅ VkShaderModule a partir de SPIR-V |
| 3. Texture Cache | `native/texture_cache.h/.cpp` | ✅ Staging upload, mipmaps, BCn, evicção LRU |
| 4. Render Targets | `native/render_target.h/.cpp` | ✅ CreateColor/Depth, Resolve blit/copy |
| 5. Pipeline Cache | `native/pipeline_cache.h/.cpp` | ✅ Render pass + layout + VkPipeline |
| 6. Command Buffer | `native/command_buffer.h/.cpp` | ✅ BeginFrame/EndFrame, Draw/Indexed, BindPipeline, SetViewport/Scissor, Submit |
| 7. Eng. Reversa | `docs/native_renderer/07_*.md` | ✅ Análise XML: 154 passes, 750 draws, classificação por tipo |
| Hook IssueDraw | `vulkan/command_processor.cpp` | ✅ Extrai viewport, scissor, blend, depth, shaders, RTs; constrói NativePipelineState; registra draw |
| Hook EndPresent | `xenos_graphics_driver_base.cpp` | ✅ Detecta modo nativo, delega ao XenosPresentation |
| Frame lifecycle | `vulkan/command_processor.cpp` | ✅ BeginFrame/EndFrame/Submit wired |

### Jogo (`mgs5-recomp`, branch `master`)
- `docs/NATIVE_RENDERER_PLAN.md` — plano de alto nível
- `docs/native_renderer/00-07_*.md` — subplanos por módulo

## 2. O que falta para um frame nativo funcional

### Fase A — RT binding nativo (bloqueio principal)
**Problema:** O hook extrai estado mas não cria/bind native RTs. O Xenos usa EDRAM tiles; o nativo precisa de VkImage/VkFramebuffer.

**Tarefas:**
1. No hook, criar native RTs a partir de `render_target_cache_->GetLastUpdateAccumulatedRenderTargets()` (width/height/format/MSAA).
2. Criar VkFramebuffer (ou usar dynamic rendering) com color + depth attachments.
3. Bind framebuffer antes de gravar draws.
4. Transicionar layouts.

**Estimativa:** 1–2 semanas.

### Fase B — Blend mapping para VkBlendFactor
**Problema:** Blend extraído (RB_BLENDCONTROL0) mas não mapeado para VkPipelineColorBlendAttachmentState.

**Tarefas:**
1. Mapear `xenos::BlendFactor` → `VkBlendFactor` (já tem helper no hook, mas não preenche native_state.color_blend).
2. Preencher `native_state.color_blend` e `blend_attachments` no hook.
3. Testar com draws que usam blend.

**Estimativa:** 2–3 dias.

### Fase C — Present nativo via swapchain
**Problema:** Present delega ao XenosPresentation. O native cmd buffer é submetido separadamente.

**Tarefas:**
1. Reusar o swapchain do XenosPresentation (ou criar swapchain nativo).
2. Após Submit do native cmd buffer, chamar vkQueuePresentKHR com o swapchain image.
3. Sincronizar (semaphore/fence) entre native submit e present.

**Estimativa:** 1 semana.

### Fase D — Interceptação completa de draws
**Problema:** O hook retorna `true` (skip Xenos) mas não traduz todo o estado. Draws nativos são gravados mas a imagem não aparece porque RTs não estão bindados.

**Tarefas:**
1. Após Fase A (RT binding), o hook deve:
   - Criar/bind native RTs.
   - Bind pipeline.
   - Set viewport/scissor.
   - Record draw.
2. Verificar que o frame aparece (mesmo que incorreto).

**Estimativa:** 2–3 semanas (depende de A).

### Fase E — Paridade visual e performance
**Tarefas:**
1. Comparar screenshots (native vs Xenos) em cenas de referência.
2. Ajustar blend, depth, RT formats.
3. Medir FPS e validar ganho ≥ 2x.
4. Fallback automático se native falhar.

**Estimativa:** 2–3 semanas.

## 3. Ordem de execução recomendada

```
Fase A (RT binding) ──► Fase D (draws aparecem) ──► Fase E (paridade)
         │
         └──► Fase B (blend) [paralelo]
         └──► Fase C (present) [paralelo]
```

## 4. Critérios de sucesso

- Boot ≥ 80 fps (vs 44,5 atual) com renderer nativo.
- Prólogo ≥ 60 fps (vs 28,1 atual).
- Diferença de imagem ≤ 2% (vs Xenos) em cenas de referência.
- Zero crashes em 30 min de gameplay.
- Fallback automático para Xenos em caso de falha.

## 5. Riscos

| Risco | Mitigação |
|---|---|
| RT binding complexo (MSAA, depth formats) | Começar com 1x MSAA, color-only |
| Blend mapping incorreto | Testar com draws de UI (blend simples) primeiro |
| Present via swapchain duplicado | Reusar XenosPresentation swapchain |
| Esforço subestimado | Fases curtas com entregáveis mensuráveis |

## 6. Próximo passo imediato

**Fase A: RT binding nativo.** Criar native RTs a partir dos accumulated render targets do Xenos cache, criar VkFramebuffer, bindar antes de gravar draws. Este é o bloqueio principal para o frame aparecer.
PY