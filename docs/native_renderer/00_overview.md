# Renderizador Nativo — Subplanos por Módulo

Índice dos subplanos. Cada módulo tem tarefas, dependências e critérios de aceite.

1. [Toggle & Fallback](01_toggle_fallback.md)
2. [Shader Cache](02_shader_cache.md)
3. [Texture Cache](03_texture_cache.md)
4. [Render Targets](04_render_targets.md)
5. [Pipeline State Cache](05_pipeline_state.md)
6. [Command Buffer](06_command_buffer.md)
7. [Engenharia Reversa de Passes](07_reverse_engineering.md)

**Regra:** o Xenos emulado permanece intacto e é o fallback padrão até o nativo passar
os critérios de paridade (diff ≤2%, zero crashes em 30 min).
PY