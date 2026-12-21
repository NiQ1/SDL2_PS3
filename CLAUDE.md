About this fork (SDL2_PS3):

The policy below is upstream SDL's (libsdl-org), kept here as it came. It
applies only to contributions to the upstream SDL projects. It does not
apply to this fork: work done here, including code written with AI, is
not contributed back upstream, and AI may be used to write code for it.
Anything taken from this fork to propose upstream must follow upstream's
policy below.

Merging SDL3 (or porting SDL3 to the PS3 or the Xbox 360): read first

Before merging any SDL3 code into this tree, or porting SDL3 to these
consoles, do all of this, even if the merge seems to apply cleanly: some
fork changes won't conflict, but will break the build or the consoles
when SDL3's code replaces SDL2's.

1. Find every fork change to SDL's own code that SDL3 needs reworked:
       git grep -n "SDL3-MERGE"
   The comment at each hit says what to do.
2. Read "Merging SDL3" at the end of README.PS3, which lists those changes
   and how to rework each one.
3. Read docs/README-storage-backport.md (SDL3's storage API, backported to
   SDL2 here), README.PS3 and README.Xbox360.

Fork changes that must be removed or reworked for SDL3:
- SupportsTextureFormat: a renderer hook in src/render/SDL_sysrender.h,
  checked in IsSupportedFormat() in src/render/SDL_render.c (which
  SDL_CreateTextureFromSurface() now also uses), and set by the PS3
  renderer (src/render/ps3/SDL_PS3render.c). It's not upstream SDL: it
  exists because SDL2's SDL_RendererInfo holds only 16 texture formats.
  SDL3 has no such limit. Remove the hook from SDL_sysrender.h and
  SDL_render.c, put back upstream's code in SDL_CreateTextureFromSurface(),
  and have the PS3 renderer add every format it takes with
  SDL_AddSupportedTextureFormat() instead.

--- Upstream SDL's policy ---

AI must not be used to generate code for contributions to this project.

"AI" in this case means a Large Language Model ("LLM"), such as ChatGPT,
Claude, Copilot, Grok, etc.

AI-generated code is based upon sources of unknown origins and may not be
compatible with the Zlib license, or may introduce conflicting license terms
if they include code from other projects.

AI can be used to identify issues with contributions to this project, but the
solutions to those issues should be authored by humans.

We have found that AI will frequently hallucinate issues that are not actually
problems in practice, report incorrect information, and describe problems that
are actually not issues at all. If AI identifies a problem with this codebase,
please make sure you understand what it is saying and have independently
confirmed that the issue exists before submitting a bug report or pull request.

Any pull request to this project will ask you to confirm that you are the
author and that you are contributing your changes under the Zlib license.


