#include "tie_runtime/presentation/presentation.h"

#include <limits.h>
#include <string.h>

#define TIE_PRESENTATION_RESIZE_SETTLE_US 150000u
/* Follow-window frame width bounds: 4:3 and 32:9. Aeron adds bars outside them. */
#define TIE_PRESENTATION_MIN_WIDTH (4 * TIE_PRESENTATION_LOGICAL_HEIGHT / 3)
#define TIE_PRESENTATION_MAX_WIDTH (32 * TIE_PRESENTATION_LOGICAL_HEIGHT / 9)

typedef struct TiePresentationState {
	int initialized;
	int follow_window;
	TieAspectRatio modern_aspect;
	TiePresentationLayout layout;
	int observed_pixel_width;
	int observed_pixel_height;
	uint64_t observed_stable_us;
	TiePresentationChange pending_changes;
} TiePresentationState;

static TiePresentationState g_presentation;

static int TiePresentation_GreatestCommonDivisor(int a, int b) {
	while (b != 0) {
		const int remainder = a % b;
		a = b;
		b = remainder;
	}
	return a;
}

static int TiePresentation_CalculateRenderWidth(int height, TieAspectRatio aspect, int* out_width) {
	const int64_t width = ((int64_t)height * aspect.width + aspect.height / 2) / aspect.height;
	if (!out_width || height <= 0 || width <= 0 || width > INT_MAX)
		return 0;
	*out_width = (int)width;
	return 1;
}

static int TiePresentation_ComputeFullHeightRect(int bounds_width, int bounds_height, TieAspectRatio aspect,
												 AeronRectI* out) {
	const int64_t width = ((int64_t)bounds_height * aspect.width + aspect.height / 2) / aspect.height;
	if (!out || bounds_width <= 0 || bounds_height <= 0 || aspect.width <= 0 || aspect.height <= 0 ||
		width <= 0 || width > INT_MAX)
		return 0;
	*out = (AeronRectI) { (bounds_width - (int)width) / 2, 0, (int)width, bounds_height };
	return 1;
}

static int TiePresentation_UpdateLogicalLayout(int window_width, int window_height, int force) {
	TiePresentationLayout* layout = &g_presentation.layout;
	AeronRectI modern;
	AeronRectI classic;
	int64_t logical_width64;
	int logical_width;

	if (window_width <= 0 || window_height <= 0)
		return 0;
	logical_width64 =
		((int64_t)TIE_PRESENTATION_LOGICAL_HEIGHT * window_width + window_height / 2) / window_height;
	if (logical_width64 <= 0 || logical_width64 > INT_MAX)
		return 0;
	logical_width = (int)logical_width64;
	if (g_presentation.follow_window) {
		if (logical_width < TIE_PRESENTATION_MIN_WIDTH)
			logical_width = TIE_PRESENTATION_MIN_WIDTH;
		if (logical_width > TIE_PRESENTATION_MAX_WIDTH)
			logical_width = TIE_PRESENTATION_MAX_WIDTH;
		modern = (AeronRectI) { 0, 0, logical_width, TIE_PRESENTATION_LOGICAL_HEIGHT };
		g_presentation.modern_aspect = (TieAspectRatio) { logical_width, TIE_PRESENTATION_LOGICAL_HEIGHT };
	} else if (!TiePresentation_ComputeFullHeightRect(logical_width, TIE_PRESENTATION_LOGICAL_HEIGHT,
													  g_presentation.modern_aspect, &modern)) {
		return 0;
	}
	if (!TiePresentation_ComputeFullHeightRect(logical_width, TIE_PRESENTATION_LOGICAL_HEIGHT,
											   (TieAspectRatio) { 4, 3 }, &classic)) {
		return 0;
	}
	if (!force && layout->frame.width == logical_width &&
		layout->frame.height == TIE_PRESENTATION_LOGICAL_HEIGHT) {
		return 0;
	}
	if (!Aeron_SetLogicalSize(logical_width, TIE_PRESENTATION_LOGICAL_HEIGHT)) {
		return 0;
	}
	layout->frame = (AeronRectI) { 0, 0, logical_width, TIE_PRESENTATION_LOGICAL_HEIGHT };
	layout->modern = modern;
	layout->classic = classic;
	layout->split_scissor = (AeronRectI) {
		logical_width / 2,
		0,
		logical_width - logical_width / 2,
		TIE_PRESENTATION_LOGICAL_HEIGHT,
	};
	return 1;
}

static void TiePresentation_ApplyWindowAspect(TieAspectRatio aspect, const char* resize_message) {
	if (!Aeron_SetWindowAspectRatio(aspect.width, aspect.height)) {
		Aeron_LogWarn("tie.presentation", "window aspect constraint %d:%d was not applied", aspect.width,
					  aspect.height);
	}
	if (!Aeron_ResizeWindowToAspect(aspect.width, aspect.height)) {
		Aeron_LogWarn("tie.presentation", "%s to %d:%d was not applied", resize_message, aspect.width,
					  aspect.height);
	}
}

/* Re-reads the window, rebuilds the layout and render size, and flags both as changed. */
static int TiePresentation_RefreshAfterChange(void) {
	int window_width;
	int window_height;
	int pixel_width;
	int pixel_height;
	int render_width;

	if (!Aeron_GetWindowSize(&window_width, &window_height) ||
		!TiePresentation_UpdateLogicalLayout(window_width, window_height, 1) ||
		!Aeron_GetPresentationPixelSize(&pixel_width, &pixel_height) ||
		!TiePresentation_CalculateRenderWidth(pixel_height, g_presentation.modern_aspect, &render_width))
		return 0;
	g_presentation.observed_pixel_width = pixel_width;
	g_presentation.observed_pixel_height = pixel_height;
	g_presentation.observed_stable_us = 0;
	g_presentation.layout.render_width = render_width;
	g_presentation.layout.render_height = pixel_height;
	g_presentation.layout.render_generation++;
	g_presentation.pending_changes =
		(TiePresentationChange)(TIE_PRESENTATION_CHANGE_LAYOUT | TIE_PRESENTATION_CHANGE_RENDER_SIZE);
	Aeron_LogInfo("tie.presentation", "aspect %d:%d, logical %dx%d, render %dx%d%s",
				  g_presentation.modern_aspect.width, g_presentation.modern_aspect.height,
				  g_presentation.layout.frame.width, g_presentation.layout.frame.height, render_width,
				  pixel_height, g_presentation.follow_window ? " (follows window)" : "");
	return 1;
}

int TiePresentation_Init(TieAspectRatio fixed_aspect, int follow_window) {
	int divisor;
	int window_width;
	int window_height;
	int pixel_width;
	int pixel_height;
	int render_width;

	if (g_presentation.initialized || fixed_aspect.width <= 0 || fixed_aspect.height <= 0) {
		return 0;
	}
	divisor = TiePresentation_GreatestCommonDivisor(fixed_aspect.width, fixed_aspect.height);
	fixed_aspect.width /= divisor;
	fixed_aspect.height /= divisor;
	memset(&g_presentation, 0, sizeof g_presentation);
	g_presentation.modern_aspect = fixed_aspect;
	g_presentation.follow_window = follow_window != 0;

	if (!g_presentation.follow_window)
		TiePresentation_ApplyWindowAspect(fixed_aspect, "initial window resize");
	if (!Aeron_GetWindowSize(&window_width, &window_height) ||
		!TiePresentation_UpdateLogicalLayout(window_width, window_height, 1) ||
		!Aeron_GetPresentationPixelSize(&pixel_width, &pixel_height) ||
		!TiePresentation_CalculateRenderWidth(pixel_height, g_presentation.modern_aspect, &render_width)) {
		memset(&g_presentation, 0, sizeof g_presentation);
		return 0;
	}
	g_presentation.observed_pixel_width = pixel_width;
	g_presentation.observed_pixel_height = pixel_height;
	g_presentation.layout.render_width = render_width;
	g_presentation.layout.render_height = pixel_height;
	g_presentation.layout.render_generation = 1;
	g_presentation.initialized = 1;
	Aeron_LogInfo("tie.presentation", "aspect %d:%d, logical %dx%d, render %dx%d%s",
				  g_presentation.modern_aspect.width, g_presentation.modern_aspect.height,
				  g_presentation.layout.frame.width, g_presentation.layout.frame.height, render_width,
				  pixel_height, g_presentation.follow_window ? " (follows window)" : "");
	return 1;
}

int TiePresentation_SetModernAspect(TieAspectRatio modern_aspect) {
	if (!g_presentation.initialized || modern_aspect.width <= 0 || modern_aspect.height <= 0)
		return 0;
	/* The widescreen setting owns the aspect while the frame follows the window. */
	if (g_presentation.follow_window)
		return 1;
	const int divisor = TiePresentation_GreatestCommonDivisor(modern_aspect.width, modern_aspect.height);
	modern_aspect.width /= divisor;
	modern_aspect.height /= divisor;
	if (modern_aspect.width == g_presentation.modern_aspect.width &&
		modern_aspect.height == g_presentation.modern_aspect.height)
		return 1;
	g_presentation.modern_aspect = modern_aspect;
	TiePresentation_ApplyWindowAspect(modern_aspect, "window resize");
	return TiePresentation_RefreshAfterChange();
}

TiePresentationChange TiePresentation_BeginFrame(const AeronInputSnapshot* input, int32_t delta_us) {
	TiePresentationChange change = g_presentation.pending_changes;
	g_presentation.pending_changes = TIE_PRESENTATION_CHANGE_NONE;
	int pixel_width;
	int pixel_height;
	int render_width;

	if (!g_presentation.initialized)
		return change;
	if (input && TiePresentation_UpdateLogicalLayout(input->window_width, input->window_height, 0)) {
		change = (TiePresentationChange)(change | TIE_PRESENTATION_CHANGE_LAYOUT);
	}
	if (!Aeron_GetPresentationPixelSize(&pixel_width, &pixel_height))
		return change;
	if (pixel_width != g_presentation.observed_pixel_width ||
		pixel_height != g_presentation.observed_pixel_height) {
		g_presentation.observed_pixel_width = pixel_width;
		g_presentation.observed_pixel_height = pixel_height;
		g_presentation.observed_stable_us = 0;
		return change;
	}
	if (delta_us > 0 && g_presentation.observed_stable_us < TIE_PRESENTATION_RESIZE_SETTLE_US) {
		const uint64_t remaining_us = TIE_PRESENTATION_RESIZE_SETTLE_US - g_presentation.observed_stable_us;
		const uint64_t advance_us = (uint32_t)delta_us;
		g_presentation.observed_stable_us += advance_us < remaining_us ? advance_us : remaining_us;
	}
	if (g_presentation.observed_stable_us < TIE_PRESENTATION_RESIZE_SETTLE_US ||
		!TiePresentation_CalculateRenderWidth(pixel_height, g_presentation.modern_aspect, &render_width) ||
		(render_width == g_presentation.layout.render_width &&
		 pixel_height == g_presentation.layout.render_height)) {
		return change;
	}
	g_presentation.layout.render_width = render_width;
	g_presentation.layout.render_height = pixel_height;
	g_presentation.layout.render_generation++;
	change = (TiePresentationChange)(change | TIE_PRESENTATION_CHANGE_RENDER_SIZE);
	Aeron_LogInfo("tie.presentation", "physical render size: %dx%d", render_width, pixel_height);
	return change;
}

const TiePresentationLayout* TiePresentation_Layout(void) {
	return g_presentation.initialized ? &g_presentation.layout : NULL;
}

TieAspectRatio TiePresentation_ModernAspect(void) { return g_presentation.modern_aspect; }

void TiePresentation_FromClassic(float classic_x, float classic_y, int classic_width, int classic_height,
								 float* logical_x, float* logical_y) {
	const AeronRectI* rect = &g_presentation.layout.classic;
	if (!g_presentation.initialized || classic_width <= 0 || classic_height <= 0) {
		return;
	}
	if (logical_x) {
		*logical_x = (float)rect->x + classic_x * (float)rect->width / (float)classic_width;
	}
	if (logical_y) {
		*logical_y = (float)rect->y + classic_y * (float)rect->height / (float)classic_height;
	}
}

void TiePresentation_Shutdown(void) { memset(&g_presentation, 0, sizeof g_presentation); }
