/* isp_abi_expect.h - X-macro table of the ISP module struct layouts, recovered from
 * the disassembly of the device's /app/lib/libisp.so (Hi3519V101 V1.0.4.0 B040):
 * HI_MPI_ISP_Get{NR,DP,YuvSharpen,BayerSharpen}Attr, re/evidence/dis_HI_MPI_ISP_Get*Attr.txt
 * (ABI_CHECK.md section 11).  Included by isp_abi.h (our structs) and by
 * tests/abi_sdkcheck.c (SDK V1.0.5.0 headers). */
/* GetNRAttr 301d4: str [r7]=bEnable, [r7,#4]=enOpType, strb #8/#9 manual, 16 x strb from #10 */
AE_OFS(ISP_NR_ATTR_S, bEnable, 0, "bEnable")
AE_OFS(ISP_NR_ATTR_S, enOpType, 4, "enOpType")
AE_OFS(ISP_NR_ATTR_S, stManual.u8Thresh, 8, "stManual.u8Thresh")
AE_OFS(ISP_NR_ATTR_S, stManual.u8ThreshLong, 9, "stManual.u8ThreshLong")
AE_OFS(ISP_NR_ATTR_S, stAuto.au8Thresh, 10, "stAuto.au8Thresh")
AE_SIZE(ISP_NR_ATTR_S, 28, "(10 + 16 bytes, 4-aligned)")
/* GetDPAttr 2d410: dynamic #0..#12, static bEnable #16, counts #20/#22, bright table #24
 * (4095 words), dark table memset at #16404 len 16380, bShow at #32768+16 */
AE_OFS(ISP_DP_ATTR_S, stDynamicAttr.bEnable, 0, "stDynamicAttr.bEnable")
AE_OFS(ISP_DP_ATTR_S, stDynamicAttr.u16Slope, 4, "u16Slope")
AE_OFS(ISP_DP_ATTR_S, stDynamicAttr.u16Thresh, 6, "u16Thresh")
AE_OFS(ISP_DP_ATTR_S, stDynamicAttr.u16LineThresh, 8, "u16LineThresh")
AE_OFS(ISP_DP_ATTR_S, stDynamicAttr.u16HpThresh, 10, "u16HpThresh")
AE_OFS(ISP_DP_ATTR_S, stDynamicAttr.u8BlendRatio, 12, "u8BlendRatio")
AE_OFS(ISP_DP_ATTR_S, stStaticAttr.bEnable, 16, "stStaticAttr.bEnable")
AE_OFS(ISP_DP_ATTR_S, stStaticAttr.u16BrightCount, 20, "u16BrightCount")
AE_OFS(ISP_DP_ATTR_S, stStaticAttr.u16DarkCount, 22, "u16DarkCount")
AE_OFS(ISP_DP_ATTR_S, stStaticAttr.au32BrightTable, 24, "au32BrightTable")
AE_OFS(ISP_DP_ATTR_S, stStaticAttr.au32DarkTable, 16404, "au32DarkTable")
AE_OFS(ISP_DP_ATTR_S, stStaticAttr.bShow, 32784, "bShow")
AE_SIZE(ISP_DP_ATTR_S, 32788, "")
/* GetYuvSharpenAttr 33988: [r4]=bEnable, #4 enOpType, #8 bEnLowLumaShoot, strb #12..#21,
 * LumaThd #22.., LumaWgt #26..; auto from #32: 16 BOOLs, u8 arrays at #96,#112..#240,
 * LumaThd[4][16] #256, LumaWgt #320 */
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, bEnable, 0, "bEnable")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, enOpType, 4, "enOpType")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stManual.bEnLowLumaShoot, 8, "stManual.bEnLowLumaShoot")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stManual.u8TextureSt, 12, "stManual.u8TextureSt")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stManual.u8EdgeSt, 13, "stManual.u8EdgeSt")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stManual.u8JagCtrl, 18, "stManual.u8JagCtrl")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stManual.au8LumaThd, 22, "stManual.au8LumaThd")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stManual.au8LumaWgt, 26, "stManual.au8LumaWgt")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stAuto.abEnLowLumaShoot, 32, "stAuto.abEnLowLumaShoot")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stAuto.au8TextureSt, 96, "stAuto.au8TextureSt")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stAuto.au8EdgeSt, 112, "stAuto.au8EdgeSt")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stAuto.au8JagCtrl, 192, "stAuto.au8JagCtrl")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stAuto.au8DetailCtrl, 240, "stAuto.au8DetailCtrl")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stAuto.au8LumaThd, 256, "stAuto.au8LumaThd")
AE_OFS(ISP_YUV_SHARPEN_ATTR_S, stAuto.au8LumaWgt, 320, "stAuto.au8LumaWgt")
AE_SIZE(ISP_YUV_SHARPEN_ATTR_S, 384, "")
/* GetBayerSharpenAttr 32ab0: [r7]=bEnable, #4 enShpAlgSel, #8 enOpType, manual #12..#19,
 * auto astShp from #20 (4 bytes each), astShpEx from #84 */
AE_OFS(ISP_BAYER_SHARPEN_ATTR_S, bEnable, 0, "bEnable")
AE_OFS(ISP_BAYER_SHARPEN_ATTR_S, enShpAlgSel, 4, "enShpAlgSel")
AE_OFS(ISP_BAYER_SHARPEN_ATTR_S, enOpType, 8, "enOpType")
AE_OFS(ISP_BAYER_SHARPEN_ATTR_S, stManual.stShp.u8SharpenD, 12, "stManual.stShp")
AE_OFS(ISP_BAYER_SHARPEN_ATTR_S, stManual.stShp.u16LumaThd, 14, "stManual.stShp.u16LumaThd")
AE_OFS(ISP_BAYER_SHARPEN_ATTR_S, stManual.stShpEx, 16, "stManual.stShpEx")
AE_OFS(ISP_BAYER_SHARPEN_ATTR_S, stAuto.astShp, 20, "stAuto.astShp")
AE_OFS(ISP_BAYER_SHARPEN_ATTR_S, stAuto.astShpEx, 84, "stAuto.astShpEx")
AE_SIZE(ISP_BAYER_SHARPEN_ATTR_S, 148, "")
