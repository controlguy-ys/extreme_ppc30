#ifndef PPC_DSP_FFT_H
#define PPC_DSP_FFT_H

#include "PpcUiCore.h"

enum
{
	PPC_FFT_N = 256U,
	PPC_FFT_HALF = 128U,
	PPC_WF_ROWS = 96U
};

#define PPC_FFT_FS_HZ 100.0f

void PpcDspFft_Init(void);
void PpcDspFft_ComputeAndPush(const float *ring256, unsigned int head,
	float scale_full, unsigned char push_wf);

const unsigned char *PpcDspFft_GetSpectrum(void);
const unsigned char *PpcDspFft_GetPeaks(void);
const float *PpcDspFft_GetMagDb(void);
float PpcDspFft_GetPeakHz(void);
float PpcDspFft_GetPeakDb(void);
float PpcDspFft_GetBinDb(unsigned int bin);
const unsigned char *PpcDspFft_GetWaterfallRow(unsigned int age_0_newest);
unsigned long PpcDspFft_InfernoColor(unsigned char v);

void PpcUi_RenderFftWaterfall(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long spec_h, signed long wf_h,
	unsigned int *cursor_bin, unsigned char draw_axis_labels);

#endif
