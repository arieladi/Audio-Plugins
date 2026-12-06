muFFT core, https://github.com/Themaister/muFFT
Pinned upstream commit: 47bb08652eab399c2c7d460abe5184857110f130
License: MIT, reproduced in COPYING and retained in each upstream source file.

The ten upstream core/header/license files are copied without modification.
Upstream benchmark/test programs, FFTW integration, GPLv2 license file,
build system and repository metadata are not included or linked.

ADI Still builds the portable dispatcher/core plus separate SSE, SSE3 and
AVX translation units on x86. Only kernel.avx.c receives the AVX compiler
option. No AVX2/FMA or whole-program AVX option is enabled.

EngineFftPlan owns mutable plans and staging privately per engine. Its AVX
path is selected only after the upstream CPU/OS state check, for transforms
of at least 16384 samples. Smaller transforms and unsupported machines retain
the existing PFFFT path. Full transform geometry and inverse normalization
are unchanged. This integration is independently written; no commercial
plugin binary or implementation is part of this dependency.
