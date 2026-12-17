/* What snesrecomp's renderer can call but doesn't for this game's pictures: widescreen, HD frames and
 * its older renderer. Declared loosely, so its headers stay out of here. */
#define STUB(name) int name(void); int name(void) { return 0; }
STUB(ppu_draw_whole_line_legacy)
STUB(SnesHdFrameAddPicture)
STUB(SnesHdFrameCreate)
STUB(SnesHdFrameDestroy)
STUB(SnesHdFrameSeal)
STUB(SnesHdFrameSetLine)
STUB(SnesHdFrameSetSampling)
STUB(WsShadowLayerActive)
STUB(WsShadowOnVramWrite)
STUB(WsShadowPresentWorldY)
STUB(WsShadowScrollY)
STUB(WsShadowTile)
STUB(WsShadowWorldX)
