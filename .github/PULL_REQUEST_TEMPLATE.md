## Summary

Briefly describe what changed and why.

## Checklist

- [ ] `KHUSH_BUILD=all ./build.sh` passes (or `cd webui && npm run build` for UI/translation changes)
- [ ] Kernel functions stay within `-Wframe-larger-than=2048` and keep debug code under `#ifdef KHUSH_DEBUG`
- [ ] Default policy stays empty (no hardcoded packages or paths)
- [ ] Changed files keep matching `SPDX-License-Identifier` headers
