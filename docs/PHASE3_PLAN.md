# Plano da Fase 3 — Otimização de host e port ARM64/Switch

**Escopo:** a Fase 2 entregou o jogo renderizado e jogável via ReXGlue (boot → título →
prólogo). Esta fase ataca o desempenho sustentado no host x86-64 e prepara o port para
ARM64 (Android, depois Switch), sempre com a disciplina de *medir → alterar → medir → manter
apenas ganhos reproduzíveis*.

## Sequência de trabalho (definida pelo usuário)

1. **resolve** — reduzir o custo de resolve/clear/dump de EDRAM. *(feito: dump division +3,5%;
   recíproco de pitch no transfer shader +7,7% boot / +4,5% prólogo; ver "Item 1 — resolve" e
   "Item 1 (continuação)")*
2. **queries** — occlusion queries reais. *(verificado: o jogo não usa no trajeto validado; ver
   "Item 2 — queries")*
3. **resolução** — resolução interna <1×. *(implementado como opção experimental
   `gpu.resolution_downscale=2`, padrão 1/nativo; boot +76%, UI correta; cena 3D do gameplay com
   artefato em blocos — ver "Item 3 — resolução")*
4. **testes** — suíte de testes.
5. **port android** — backend/toolchain Android.
6. **port switch** — backend libnx/deko3d.

## Status

- **Fase 2 concluída** (boot → título → `PRESS START` → perfil → avatar → **Prologue: Awakening**
  jogável; save persistente; input USB/XInput real).
- **Fase 3 em andamento.** Gargalo identificado: **GPU** (não CPU), trabalho quase fixo por
  frame (draws/EDRAM/resolves), não proporcional a pixels.

## Baseline medido (host i3-10100F + RX550, 1280×720, vsync off, Release)

| Cena | D3D12 | Vulkan | Fonte |
|---|---|---|---|
| boot/loading | 38,0 fps | **40,0 fps (+5%)** | logger temporário de swap (2026-12-22) |
| prólogo jogável | 27,3 fps | **28,1 fps** | D3D12: PresentMon (ADR 0001); Vulkan: logger de swap (2026-12-24) |

Ganhos já aplicados e mantidos:
- `gpu.xenos.execute_unclipped_draw_vs_on_cpu = true` (boot +56%, prólogo +43%).
- Throttle de `KernelThread::WriteKernelTime` a 1 ms (`rexglue-mgs5-runtime-perf.patch`, CPU, sem FPS).
- Backend padrão **Vulkan** (+5% no boot, alinhado ao alvo ARM64).
- Remoção da divisão em runtime no shader de dump do Vulkan (**+3,5%** no boot: 40,0 → 41,4 fps;
  `patches/rexglue-mgs5-vulkan-dump-source-tiles.patch`, ver "Item 1 — resolve" abaixo).

## Backlog priorizado

### A. Medições decisivas (baratas, antes de qualquer código novo)
1. **Medir prólogo jogável no Vulkan** (só há número D3D12 de 27,3 fps) — confirmar se o +5%
   do boot se mantém no gameplay.
2. **~~Analisar a captura RenderDoc~~** — o pacote portátil do RenderDoc não traz `renderdoc.pyd`
   nem executa scripts via `qrenderdoc --python`; a análise por GPU counters está bloqueada. Em
   vez disso, a análise estrutural do XML convertido revelou a composição do frame (ver B.3).

### B. Renderer/GPU (onde está o teto)
3. **Redução de resolves/clears de EDRAM** — o trabalho "quase fixo por frame". Medição estrutural
   da captura D3D12 (frame 309, XML convertido): ~750 draws + **168 Dispatches** (resolve de
   tiles EDRAM; grupos com Y=45/23/12/90/64/128 ≈ alturas de EDRAM) + **49 CopyTextureRegion**
   (492×360, 984×720, 246×180, 123×90, 1280×720 — resolve em várias resoluções) + **339
   ResourceBarrier** (~678 transições). Sem `ResolveSubresource`: o backend resolve EDRAM via
   compute/copy, e esse custo escala com a extensão do EDRAM — é ele que satura a GPU. Candidatos:
   resolve parcial (só região usada/dirty em vez de EDRAM inteiro); auditoria de
   `direct_host_resolve` e `pre_mask_resolve_l2_block`; estender `DrawExtentEstimator` para
   clamp de scissor/MRT (`mrt_edram_used_range_clamp_to_min`).
4. **Resolução interna <1×** — alavanca estrutural já identificada como o maior ganho para
   GPU-bound; mudança estrutural (escala de EDRAM/RT/resolves). Inevitável para o Switch.
5. ~~**Occlusion queries reais** — hoje `query_occlusion_fake_sample_count=1000` retorna valor
   fake; se o jogo culla por oclusão, queries reais podem cortar draws.~~ Ver "Item 2 — queries":
   o SDK já implementa queries reais e o jogo não emite queries no trajeto validado.
6. **Tornar seguros os cvars de +2–4%** rejeitados por risco de coerência
   (`readback_memexport=false` +3,6%; `clear_memory_page_state=false` +2,2%) via dirty-tracking
   seletivo em vez de desligar globalmente.

### C. CPU (pouco ganho restante no host)
7. 5 threads guest saturadas; `WriteKernelTime` já throttleado; `MaybeYield` sem ganho.
   Prioridade baixa no x86-64.

### D. Port ARM64 (objetivo final)
8. Otimizações devem ser portáveis (conceitos Vulkan/EDRAM, não D3D12-específicas).
   Bloqueios atuais: Android NDK Clang 19 (<20) + falta `rex/main_android.h`; Switch sem
   backend libnx/deko3d no SDK v0.11; Windows ARM64 sem CRT MSVC. Ver `docs/ARM64_BRINGUP.md`.

## Análise do caminho de extent estimation (2026-12-22)

- A estimativa de extensão (`DrawExtentEstimator::EstimateMaxY`) vive em
  `src/gpu/xenos/pipeline/render_target/cache.cpp` (cache **compartilhado** entre D3D12 e
  Vulkan), portanto `execute_unclipped_draw_vs_on_cpu` **já vale para os dois backends** — o
  +5% do Vulkan foi medido com a estimativa ativa.
- `EstimateMaxY` só executa o VS na CPU para draws **sem clip** (`clip_disable`) e com scissor
  gigante; draws **com clip** são clampados ao `viewport_bottom` (≈720) e o resolve final do
  present é legitimamente 1280×720. Os resolves de altura cheia restantes (Y≈90 grupos) são
  majoritariamente esses clamps legítimos — **a fruta baixa do extent já foi colhida**.
- Conclusão: o ganho restante exige mudança estrutural (resolução interna <1× ou resolve
  parcial/dirty), não mais cvars.

## Item 1 — resolve (2026-12-23)

Medições no Vulkan (boot/loading 1280×720, vsync off, Release, i3-10100F + RX550), com
instrumentação temporária no cache de render targets (removida depois):

- **Por frame:** ~56 resolves (copy dispatches), ~65 dumps de EDRAM, ~24 host depth stores.
  Ex.: 2240 resolves/s a 40 fps; ~124,6k grupos de dump/frame (15,9M amostras) e ~30,1k grupos
  de cópia/frame (15,4M pixels).
- **Ablação** (pular cada sub-etapa, só para limitar o custo):
  - pular o dump: **46,3 fps** vs 40,0 baseline (**+15,8%**);
  - pular a cópia: **43,0 fps** (**+7,5%**);
  - pular o host depth store: **40,8 fps** (**+2,1%**).
- **Cache de validade de dump** (mesmo RT sem `Update` que o toque desde o último dump, com
  cobertura de região): simulação mostrou que só 80/2600 dispatches (0,4% dos grupos) seriam
  evitáveis — não viável (o jogo sempre redesenha o RT entre resolves).
- **Achado:** o dump custa ~2× mais por invocação que a cópia; o shader de dump fazia uma
  **divisão inteira em runtime** (`tile_index / source_pitch_tiles`, pitch não é potência de 2)
  por invocação.
- **Otimização implementada** (`patches/rexglue-mgs5-vulkan-dump-source-tiles.patch`): o host
  calcula a linha/coluna inicial do tile na RT de origem uma vez por dispatch e passa por push
  constants; o shader soma as coordenadas em vez de dividir.
- **Resultado:** **41,4 fps vs 40,0 fps (+3,5%)**; screenshot da tela de loading pixel-idêntico
  ao baseline (0 pixels diferem >30); build limpo sem instrumentação.
- **Pendência:** a mesma divisão existe no dump do D3D12 (`d3d12/render_target_cache.cpp`, DXBC
  `OpUDiv`); portar quando/se o D3D12 voltar a ser usado.

## Item 2 — queries (2026-12-24)

- O SDK v0.11 **já implementa occlusion queries reais** nos dois backends
  (`BeginGuestOcclusionQuery` / `EndGuestOcclusionQuery` / `NormalizeOcclusionSamples` /
  `WriteGuestOcclusionResult`, gated por `gpu.xenos.occlusion_query_enable = true`), com fallback
  para `query_occlusion_fake_sample_count` (1000) só quando os recursos/estado falham. Porém o
  `EndGuestOcclusionQuery` faz `EndSubmission + AwaitAllQueueOperationsCompletion` (sync total da
  GPU) por query — seria muito caro se o jogo usasse muitas.
- **Medição (instrumentação temporária, removida):** boot/loading e prólogo jogável (harness de
  input reaplicado só para navegar; save existente), Vulkan Release:
  - **`EVENT_WRITE_ZPD` = 0 e `EVENT_WRITE_EXT` = 0 no run inteiro** (174 amostras de 1 s,
    incluindo gameplay) — o jogo **não usa occlusion queries** nesse caminho. Os
    `EVENT_WRITE` (~3,5k/s) e `EVENT_WRITE_SHD` (~0,9k/s) são eventos de sincronização, não queries.
  - **Medição pendente A.1 concluída de passagem:** prólogo jogável no Vulkan = **28,1 fps**
    (D3D12 antigo: 27,3 fps, coerente com o +3,5% do dump); boot no mesmo run 41–42,5 fps.
- **Conclusão:** nada a otimizar no caminho de queries para o trajeto validado (boot → título →
  prólogo). Se cenas futuras (mundo aberto) usarem queries, o gargalo provável é o sync por query
  no `EndGuestOcclusionQuery` — trocar por readback assíncrono/em lote antes de qualquer outra coisa.

## Item 3 — resolução interna <1× (2026-12-24)

**Sondagem de custo (exploratória, revertida):** encolher o viewport de rasterização pela metade
em ambos os eixos (área 1/4, só em `UpdateDynamicState` do Vulkan; imagem errada, só para medir)
subiu o boot/loading de **41,4 → 53,2 fps (+28,5%)**. Ou seja, ~49% do tempo de frame é custo
proporcional a pixels rasterizados (fragment/raster) — há ganho grande em resolução interna.

**Por que <1× é mudança estrutural (bloqueios mapeados):**
- `gpu.resolution_scale_x/y` é inteiro 1–8 em todo o renderer (~180 referências em 25 arquivos:
  caches de RT/textura, command processor, tradutores SPIR-V/DXBC). Escala >1 multiplica RTs
  host, buffer EDRAM, viewport/scissor, resolves, fetch; não existe representação <1×.
- Shaders de resolve copy (`resolve_fast_*`/`resolve_full_*`, bytecode pré-compilado) só têm
  variantes `_scaled` para escala inteira >1; downscale precisaria de shaders novos (upscale no
  resolve).
- `host_depth_store` (~24 dispatches/frame no boot) é SPIR-V pré-compilado sem fonte local; lê a
  imagem de depth do host em coordenadas de guest — precisaria de variante meia-res.
- Gerador de transfer shaders (~1,7k linhas) usa `tile_width_samples = 80 * scale`; adaptável se
  os tiles forem em meia-res, mas os caminhos depth/stencil/MSAA ficam por validar.
- `scaled_resolve` e `textures_resolution_scaled` são assimétricos (>1 multiplica; <1 precisaria
  dividir no fetch).

**Implementação (2026-12-24, `patches/rexglue-mgs5-vulkan-resolution-downscale.patch`):**
mecanismo **opcional** via novo setting `gpu.resolution_downscale` (Range 1–2, restart; **padrão
1 = resolução nativa no PC**). Com `2`, os render targets host (imagens, `host_extent`,
framebuffers) viram `ceil(guest/2)`; viewport/scissor e clear/stencil rects ÷2; o dump lê o RT
host em `source_pixel >> 1` (upscale nearest na escrita do EDRAM em resolução de guest); o
gerador de transfer usa tiles `80/2`×`16/2` e `pixels_to_ndc` ÷2; o shader pré-compilado
`host_depth_store` recebe patch automático dos `OpImageFetch` (coordenadas >> 1). Resolves copy
e texturas de guest ficam intactos.

Medições com `--gpu.resolution_downscale=2` (Vulkan, Release, RX550):
- boot/loading: **~73 fps vs 41,4 fps baseline (+76%)**;
- prólogo jogável: **~44,5 fps vs 28,1 fps baseline (+58%)**;
- tela de UI do boot (diálogo de autosave): visualmente equivalente ao baseline (borda de texto
  serrilhada por upscale nearest).
- **Limitação conhecida:** a cena 3D do prólogo apresenta artefato visual em blocos (~20×16 px);
  HUD/UI corretos. Causa raiz não investigada a fundo (candidatos: transfers MSAA↔1x e caminhos
  MSAA/64bpp). Por isso o padrão é 1 (nativo) e o recurso fica experimental/opt-in; útil para o
  Switch (~480p) quando o artefato 3D for resolvido.

## Item 1 (continuação) — divisões em runtime no shader de transferência (2026-12-24)

**Achado:** depois do dump, o shader de transferência (cópias de ownership/resolve entre RTs no
render pass de transferência) ainda fazia divisões inteiras em runtime por fragmento para
converter o índice de tile EDRAM em `(x, y)` usando o pitch: `source_tile_index /
source_pitch_tiles` (e `%`), e o mesmo para `host_depth_source_pitch_tiles` nos modos com host
depth source. Ablação (substituir a divisão por um valor constante, imagem errada) subiu o
boot/loading de 41,4 para **45,8 fps (+10,6%)** — teto do custo dessas divisões.

**Implementação (`patches/rexglue-mgs5-vulkan-transfer-pitch-magic.patch`, aplicar depois de
dump-source-tiles e resolution-downscale):** o host calcula o recíproco exato
`ceil(2^20 / pitch)` para pitch 1–256 e passa por push constants
(`source_pitch_magic`, `host_depth_source_pitch_magic`); o shader calcula
`q = (index * magic) >> 20` e `r = index - q * pitch`. Verificado exaustivamente em Python para
todo pitch 1..256 e índice 0..2047 (produto máximo 2,146,435,072 < 2^31; sem overflow nem
arredondamento). Layouts de push constants das pipelines de transferência incluem os novos
dwords; sem mudança visual.

**Medições (Vulkan Release, RX550, 1280×720, vsync off):**
- boot/loading: **44,6 fps vs 41,4 (+7,7%)** (44,1 só com source pitch; +0,5 com host depth);
- prólogo jogável (harness temporário reaplicado e removido): **~29,4 fps vs 28,1 (+4,5%)**,
  cena 3D/HUD corretos em capturas;
- screenshot do boot: 0 pixels diferem >30 do baseline (max diff 5, ruído de captura).

**Resultado negativo (revertido):** limitar o `renderArea` dos render passes ao scissor/altura
estimada (`height_used`) e, no render pass de transferência, ao bounding box dos retângulos
desenhados/clears reduziu a área de load/store em 3–7×, mas **não mudou o FPS no RADV/RX550**
(41,4 → 41,4). Load/store de render pass não é o gargalo nesse driver; código removido.
Também testado e revertido: eliminar as divisões constantes do shader de dump via dispatch 3D
(índice do tile/workgroup) — 44,0 → 44,0 fps (compilador já reduz divisão por constante).

## Item 1 (continuação 2) — ablação do resolve e candidatos descartados (2026-12-24)

Baseline do HEAD `6377bed` com logger temporário de swap: **44,5 fps** no boot (10 amostras).
Contagens por frame no boot (instrumentação temporária, removida): ~56 resolves; ~65 dispatches de
dump; ~12,4 mil tiles de EDRAM dumpados (1 tile = 80×16 amostras em 1x); ~30 mil grupos de cópia.
O dump cobre exatamente o footprint de EDRAM que o copy lê (arredondado a tile), então o volume é
consequência de quantos resolves o jogo faz, não de área desperdiçada.

| Experimento | Boot (fps) | Resultado |
|---|---|---|
| Dispatch do dump com 0 grupos (mantém barreiras, binds, layout e render pass end) | 49,3 | **teto +10,8%** do trabalho de compute do dump |
| Divisões restantes zeradas nos SPIR-V pré-compilados (`resolve_fast_32bpp_1x2xmsaa` ×2, `resolve_full_32bpp` ×2, `host_depth_store_1xmsaa` ×1) | 46,4 | teto **+4,3%** (superior: zerar índices também muda o padrão de acesso) |
| Layout `VK_IMAGE_LAYOUT_GENERAL` para leitura de RT (7 pontos) | 34,2 | **−23%**: RADV perde a compressão DCC do RT; rejeitado |
| Grupo do dump 8×8 / 16×16 / 16×8 / 8×16 | 44,6 / 44,6 / 44,5 / 44,5 | sem efeito; mantido 8×16 |
| Pular barreira RAR entre dumps consecutivos do mesmo RT | 44,5 | sem efeito; revertido |
| Pular transfer de volta redundante de depth (checagem exata, com stencil) | 44,5 | 0 de 30.000 pulados; revertido (ver "Origem dos transfers grandes") |
| Memexport: contagem de leituras por segundo | — | 92–98% usam o caminho **síncrono** (o fast path quase nunca é elegível sob GPU-bound) |

Conclusões:
- A sincronização do dump é dependência real (o dump lê o RT que os draws acabaram de escrever);
  não há barreira redundante relevante para remover.
- O custo restante do resolve é de volume (dump + copy) e de dependência. Só o *direct resolve*
  (RT host → guest em um passo, sem EDRAM intermediária) elimina o dump: teto **+10–15%**, mas exige
  reimplementar o copy (`resolve_copy` é SPIR-V pré-compilado sem fonte) para os formatos
  suportados. É o próximo grande item, com alto risco e precisa de decisão.
- Divisores restantes: teto +4,3%. Realizável só com semântica dos divisores (push constants de
  pitch/base) e reescrita SPIR-V com recíproco ou ponto flutuante + correção; ganho esperado menor.
- Memexport: o custo (~3,6%, medido com `readback_memexport=false`) vem do caminho síncrono por
  draw. Reduzir exige mudar o momento em que a memória do convidado fica coerente (design, não
  otimização local). Não aplicado.

Nenhum código novo foi mantido nesta rodada; a árvore do SDK foi restaurada ao estado do HEAD
`6377bed` (instrumentação e experimentos revertidos, binários reconstruídos e validados).

## Item 1 (continuação 3) — direct resolve revertido e diagnóstico de draws (2026-12-24)

**Direct resolve (32 bpp 1x), implementado e revertido.** O shader próprio (SPIR-V gerado pelo
`SPIRVBuilder`) lê o render target direto com `texelFetch`, mapeia amostra de EDRAM→RT com recíproco
de pitch e grava no destino com o mesmo tiling do copy. Elegibilidade: 32 bpp 1x, sem depth, pitch
≤ 256, um único retângulo de dump, endian ≤ 16in32, sem array. Em ~26 s de boot, ~32,9 mil resoluções
passaram pelo caminho direto.

| Medição | Fallback (dump) | Direct resolve | Ganho |
|---|---|---|---|
| Boot (fps, mediana) | 44,5 | 44,9 | +0,9% |
| Prólogo (fps, mediana, 2 pares A/B) | 29,4 / 29,4 | 30,3 / 29,6 | +0,7% a +3% (média ~+2%) |

- Imagem: boot com direto vs fallback, diferença máxima 7 (ruído de captura do próprio baseline: 6),
  nenhum pixel acima de 10. Prólogo visualmente igual. Sem VUID, validação, device lost ou falha de
  criação de pipeline.
- O teto de +10–15% não se confirmou: o shader direto lê o RT com o mesmo padrão de texel fetch do
  dump, então só remove o EDRAM intermediário e a segunda dispatch. Não atende ao critério de ganho
  reproduzível.
- Decisão: **revertido** (escolha do usuário). O SDK voltou ao estado de patches; o scaffold
  `TryDirectResolve` é do HEAD upstream e foi mantido como estava. Smoke test do boot pós-reversão:
  diferença máxima 6 vs baseline, sem erros fatais.
- Nota para medições futuras: `TryGetPipelineCreationArgumentsForDescription failed` (`vertex_shader_not_found`)
  aparece em contagens que variam entre execuções (0, 159, 320, 473, 1027) conforme o estado do
  pipeline cache. Não é sinal de regressão por si só; comparar A/B sempre no mesmo estado de cache.

**Dedupe de dumps: rejeitado.** Dumps consecutivos com o mesmo retângulo e sem nenhum `Update` (draw)
nem clear no intervalo: 1.184 de 68.000 (1,7%). Eliminá-los economiza menos de 0,2% do frame.

**Ablação de draws (boot, logger temporário, revertida):** pular `vkCmdDraw`/`vkCmdDrawIndexed`
mantendo todo o resto (binds, barreiras, dumps, copies, transfers):

| Experimento | Boot (fps) | Tempo de frame |
|---|---|---|
| Base (patches) | 44,5 | ~22,5 ms |
| Sem draws | 67,9 (+53%) | ~14,7 ms |

- Execução dos draws ≈ 7,7 ms (~34% do frame). Os ~14,7 ms restantes não são draws: incluem o dump
  (~2,4 ms, já medido), copies, transfers/clears de render target (`PerformTransfersAndResolveClears`,
  draws internos não cobertos por essa ablação), barreiras, troca de render pass e possivelmente CPU.
- Caveat: sem draws, nenhum pixel é escrito, então é um limite de ganho, não uma medição exata.
- Conclusão: o gargalo principal **não** está no draw nem no dump isoladamente. A próxima otimização
  precisa de perfil por categoria antes de implementar.

## Perfil por categoria (2026-12-24)

Ablação por categoria no boot (logger temporário, revertida; base 44,5 fps = 22,5 ms/frame). Cada
ablação pula só o trabalho da categoria, mantendo o resto. Os custos não são aditivos.

| Ablação | Boot (fps) | Custo estimado no frame |
|---|---|---|
| Sem draws (`vkCmdDraw`/`DrawIndexed`) | 67,9 | ~7,7 ms (34%) |
| Sem transfers/clears (`PerformTransfersAndResolveClears`) | 60,3 | ~5,9 ms (26%) |
| Sem dump (dispatch, medição anterior) | 49,3 | ~2,2 ms (10%) |
| Sem copy (dispatch do resolve) | 48,5 | ~1,9 ms (8%) |
| Sem dump + copy + transfers | 76,8 | sobra 13,0 ms |

Transfers (contagem com instrumentação temporária, 1.258 frames):
- ~131 draws de transfer por frame, ~178 retângulos por frame, **~23,3 milhões de pixels cobertos por
  frame** (~25× a área da tela 1280×720).
- Por faixa de área do retângulo, por frame: <16 mil px: ~61 retângulos (1,5% da área);
  16–64 mil: ~42 (7,4%); 64–256 mil: ~51 (37%); **256 mil–1 milhão: ~21 (54%)**.
- Caminho de resolve clear: 0,5% da área. O custo vem do caminho de *ownership* de EDRAM, não de clear.

Leitura:
- Transfers são o maior custo isolado (26%). Quase todo o custo está em ~21 retângulos grandes por
  frame, cada um com ~60% da tela. Hipótese a verificar: trocas de RT sobre a mesma região de EDRAM que
  copiam conteúdo que depois será sobrescrito, ou pares de RT que se alternam (ping-pong).
- Resto fora de draws/dump/copy/transfers (~5 ms): barreiras, troca de render pass, memexport (~3,6%
  medido antes) e possivelmente CPU. Não isolado.

## Origem dos transfers grandes (2026-12-24)

Instrumentação temporária em `ChangeOwnership` (`pipeline/render_target/cache.cpp`), que cria um
transfer quando um RT passa a ser dono de um intervalo de tiles de EDRAM antes owned por outro RT.

Ablação por tipo de transfer (boot, base 44,5 fps = 22,5 ms por frame):

| Ablação (ownership sem copiar o tipo) | Boot (fps) | Custo no frame |
|---|---|---|
| Sem transfers de **depth** | 51,7 | ~3,1 ms (14%) |
| Sem transfers de **color** | 49,2 | ~2,1 ms (9%) |

Origem (4.000 eventos ≥ 256 tiles, de ~190 frames):
- **Ping-pong do depth da base 0 entre 1x e 2x MSAA**: ~62% dos tiles transferidos. Ida (1x←2x) e volta
  (2x←1x) quase iguais em número (1.145 cada). Cada frame troca de MSAA ~6 vezes nesse depth.
- **Depth ↔ color na mesma base 0** (host depth): ~22% dos tiles.
- Demais bases (312, 585, 624): ~10%.

Checagem de transfer de volta redundante (5.000 transfers de depth ≥ 256 tiles): só ~17–19% ocorrem
sem nenhuma escrita de depth (proxy global: qualquer `z_write` desde que o RT intermediário assumiu a
propriedade). Previsão proporcional: ~3% do frame.

**Tentativa de pular o transfer de volta (2026-12-24, revertida):** implementada em `ChangeOwnership`
com checagem exata: o dono anterior veio de transfer, mesma base, pitch e formato, só MSAA diferente,
sem host depth, e nenhuma escrita de depth ou stencil desde que o intermediário assumiu a propriedade.

| Variante | Transfers de volta pulados | Boot (fps) | Imagem do boot vs baseline |
|---|---|---|---|
| Exata (stencil contado como escrita) | 0 de 30.000 | 44,5 | máx. 6 |
| Só `z_write` (**insegura**, medida só como teto) | 6.256 de 30.000 (21%) | 44,6 | máx. 6 |

- Por que zero na exata: o RT é D24S8 e quase todo draw com stencil ligado tem operação diferente de
  `KEEP`, então todo candidato é invalidado. Pular o transfer sem copiar o stencil perderia o stencil do
  intermediário, então essa checagem é obrigatória.
- Por que o ganho não aparece: mesmo no teto inseguro, pular 21% dos transfers de volta não mudou o FPS
  medido (44,5 → 44,6, dentro do ruído de 0,1–0,2 fps). A previsão proporcional (~3%) não se confirmou.
- Uma versão por intervalo de EDRAM (em vez do contador global) poderia aprovar mais candidatos, mas o
  teto medido já não dá ganho, então não compensa a complexidade.

Revertido com `git checkout` em `cache.cpp`, `cache.h` e `xenos_settings.h` do SDK (diff salvo fora do
repo). Build restaurado e conferido: imagem do boot com diferença máxima 5 contra `ds_baseline.png`.

Leitura: o custo vem da alternância de MSAA sobre o mesmo depth, que o jogo faz várias vezes por frame.
Cada troca copia o depth inteiro (~585 tiles). Reduzir de forma exata exige mudar quando a conversão
acontece (lazy), o que é um projeto maior, ou tornar o shader de conversão MSAA↔1x mais barato.

## Decomposição do custo do ping-pong de depth (2026-12-24)

Ablação com flag temporária (`TEMP_ABLATE_DEPTH_DRAW`, só para medir, revertida) no boot:

| Ablação | Boot (fps) | Custo no frame |
|---|---|---|
| Base | 44,6 | — |
| Pular só os `CmdVkDraw` dos transfers de depth (barreiras, binds e render pass mantidos) | 50,0 | ~2,4 ms (~11%) |
| Pular todo o ownership de depth (ablação anterior, inclui barreiras) | 51,7 | ~3,1 ms (~14%) |

- ~77% do custo de depth está nos draws de transfer. Os ~0,7 ms restantes são barreiras, transições
  e troca de render pass.
- O device expõe `VK_EXT_shader_stencil_export` (`need_stencil_bit_draws=false`), então não há 8 draws
  por bit de stencil. Essa hipótese foi descartada.
- Transfers de depth usam dynamic rendering com LOAD/STORE sobre o `host_extent` inteiro do framebuffer.
  Hipótese (não medida): o custo está nas invocações do fragment shader (uma por amostra com
  sample-rate shading) e não em largura de banda, que o tráfego estimado (dezenas de MB por frame) não
  explica sozinho.

Cobertura real do draw dentro da banda transferida:
- A scissor de tela não serve como medida: `PA_SC_SCREEN_SCISSOR` cobre a banda inteira (100% de
  cobertura em todos os draws com transfer de depth, ~48 mil eventos no boot).
- Os transfers sempre começam na tile 0 (`ChangeOwnership(key, 0, len)`): a banda vai da linha 0 até
  `EstimateMaxY`. O estimador (`draw_extent_estimator.cpp`) só dá o limite superior de Y; não há limite
  inferior. Transfer parcial (só as linhas que o draw toca) exige um estimador de Y mínimo conservador
  e ownership por faixa de linhas. Medido abaixo: não compensa.

Medição de cobertura (boot, instrumentação temporária, revertida). O estimador de vértices foi forçado com
`--gpu.xenos.execute_unclipped_draw_vs_on_cpu_with_scissor=true`, só para medir:

| Grupo de draws que geram transfer de depth | Eventos | Área da banda |
|---|---|---|
| 1–2 rects (≤ 6 índices) | ~46,8 mil | 92% |
| 7–300 índices | ~1,2 mil | 8% |
| > 300 índices | 0 | 0% |

- Nos draws de ≤ 6 índices com o estimador de vértices ativo (84%), a faixa de vértices cobre a altura
  inteira da banda (min Y < 1 px, max Y ≥ altura). Transfer parcial por linhas **não economiza nada** nesses draws.
- 73% dos eventos de ≤ 6 índices têm `z_write`. 21% são `zfunc = ALWAYS` com `z_write` e sem stencil,
  candidatos a sobrescrita total do depth. Pular por sobrescrita exige provar cobertura total em X, Y e
  amostras, incluindo bordas de meio pixel. O teto é ~21% de ~2,4 ms (~0,5 ms, ~2%).
- Nenhum evento tem `zfunc = ALWAYS` sem escrita, então a hipótese "depth não tocado" não se aplica.

Conclusão: o ping-pong vem de draws pequenos (1–2 rects) de altura inteira que leem ou escrevem depth no
outro MSAA. Não há ganho exato barato: o transfer parcial por linhas está refutado, e a sobrescrita exata
teria teto ~2%. Eliminar o custo exige mudar a representação do depth entre MSAA 1x e 2x, um projeto
grande de risco alto. O código foi revertido (SDK no estado de patches, DLLs reconstruídas e sem logger).

## Próximo passo concreto

1. **Decisão pendente:** (a) sobrescrita exata para quads `ALWAYS` + `z_write` (teto ~2%, risco médio);
   (b) mudança de representação do depth entre MSAA 1x e 2x (projeto grande, teto ~14% do depth inteiro);
   (c) seguir para os itens 4–6.
2. Não testado: LOAD/STORE do render pass de transfer sobre o `host_extent` inteiro (ganho provavelmente
   pequeno, porque o custo principal está nos draws).
3. Divisores restantes dos SPIR-V pré-compilados (teto +4,3%, médio risco) continuam como alternativa.
4. Artefato 3D do `resolution_downscale=2`: adiado por decisão do usuário (ver `PROJECT_STATE.md`).
5. **Itens 4–6 da sequência:** testes, port Android, port Switch.
6. Manter só otimizações com ganho reproduzível sem regressão (padrão nativo preservado).

## Critérios de saída (provisórios)

- Cada otimização mantida tem número de FPS/GPU antes × depois e cena reproduzível.
- Backend Vulkan validado no prólogo (não só boot) sem regressão visual.
- Backlog acima revisto com os resultados das medições A.1/A.2.


## Item 1 (continuação 4) — depth 1x↔4x lazy/cached (2026-12-25)

Implementado no SDK (`rexglue-sdk`, commit pendente) como otimização estrutural "não segura",
autorizada pelo usuário:

- Novo cvar `gpu.xenos.depth_msaa_lazy_conversion` (padrão **true**). Quando ativo, em
  `RenderTargetCache::ChangeOwnership`, trocas de ownership de depth entre RTs com a mesma
  base/pitch/formato mas `msaa_samples` diferente (1x↔4x) **não emitem transfer**; a região
  passa a pertencer ao novo RT sem conversão. Em `ClearCache`, as representações de depth
  (todos os sample counts) de uma base possuída são mantidas vivas, preservando o cache de
  ambas as representações em vez de recriá-las (e perdê-las) a cada troca.
- Efeito: elimina o ping-pong de depth entre MSAA 1x e 4x (~62% dos tiles transferidos de
  depth, ~1,9 ms/frame estimado), que antes copiava o depth inteiro (~585 tiles) a cada
  troca (~6 por frame). Medido com logger temporário: ~800 skips/s e boot estável em
  ~42,9 fps com lazy ativo vs ~36,2 fps com `=false` em runs de 30 s (wall-clock; a
  progressão do jogo difere entre as duas, então a comparação é indicativa).
- Risco: trocas MSAA passam a reutilizar dados antigos por sample count em vez de converter;
  cenas que leem depth escrito na outra contagem de amostras podem mostrar artefatos. O cvar
  permite A/B e rollback (`--gpu.xenos.depth_msaa_lazy_conversion=false`).
- Arquivos alterados no SDK: `src/gpu/xenos/xenos_settings.h`,
  `src/gpu/xenos/pipeline/render_target/cache.cpp` (ChangeOwnership, ClearCache).
