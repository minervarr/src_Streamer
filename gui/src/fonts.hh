#pragma once
// Text for every entry point that draws the GUI's screens (the interactive gui_main.cc loop and the headless
// tools/capture/main.cc snapshot tool). One RasterFont (first-party, vulkan_font_engine): NewCM10 Book / Bold /
// Italic plus the CJK/Hangul fallback faces. Glyphs are baked ON DEMAND: a codepoint the frame needs and the atlas
// lacks is recorded as a miss, Renderer::draw() bakes it and re-uploads, and the NEXT frame has it — so the caller
// re-arms one frame when Renderer::takeTextAtlasBaked() says something was baked (see gui_main.cc).

#include "raster_font.hh"
#include "text_compat.hh"   // TextCanvas / textOf(canvas)

#include <string>

class AssetReader;
class Renderer;

extern RasterFont g_text;
extern bool       g_text_ok;

// Opens the faces from `assets`. CPU-side only — no Renderer/GPU involved yet.
void init_fonts(AssetReader& assets);

// Creates the text pipeline and the atlas on `r` (call once per Renderer, after init_fonts()).
void upload_text(Renderer& r);
