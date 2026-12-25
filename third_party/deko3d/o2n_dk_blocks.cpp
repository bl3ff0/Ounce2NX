// Ounce2NX (o2n-local): one level of a block-compressed image as an image
// whose texels are its blocks. A game that compresses textures itself binds
// the texture as a render target in an uncompressed format whose texel is as
// large as a block (BC5 as RGBA32_UINT) and draws the blocks. deko3d takes a
// view's size and level offsets from the image with the view format's block
// size (ImageInfo::fromImageView), so with such a format it would take texels
// for blocks: a target four times too wide and high, and other levels than the
// one asked for. This makes an image of that level alone, in blocks. Its
// layers stay (the layer size is the whole image's).
#include "dk_image.h"

using namespace dk::detail;

extern "C" bool o2n_dk_image_blocks(DkImage* obj, DkImage const* image, uint32_t level,
                                    uint32_t format)
{
	if ((image->m_flags & DkImageFlags_PitchLinear) || image->m_tileW || image->m_tileD ||
	    image->m_numSamplesLog2 || image->m_dimsPerLayer != 2 || level >= image->m_mipLevels ||
	    !image->m_blockW || !image->m_blockH)
		return false;
	uint32_t w = image->m_dimensions[0] >> level, h = image->m_dimensions[1] >> level;
	w = ((w ? w : 1) + image->m_blockW - 1) / image->m_blockW;
	h = ((h ? h : 1) + image->m_blockH - 1) / image->m_blockH;
	uint64_t const off = level ? image->calcLevelOffset(level) : 0;
	*obj = *image;
	obj->m_format = DkImageFormat(format);
	obj->m_flags |= DkImageFlags_UsageRender;
	obj->m_dimensions[0] = w;
	obj->m_dimensions[1] = h;
	obj->m_blockW = obj->m_blockH = 1;
	obj->m_mipLevels = 1;
	obj->m_iova += off;
	obj->m_memOffset += uint32_t(off);
	// A level's tiles are no higher than it needs (adjustTileSize, dk_image.cpp).
	while (level && obj->m_tileH && (8u << (obj->m_tileH - 1)) >= h)
		obj->m_tileH--;
	return true;
}
