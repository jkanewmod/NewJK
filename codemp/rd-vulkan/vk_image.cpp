/*
===========================================================================
Copyright (C) 1999 - 2005, Id Software, Inc.
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
Copyright (C) 2013 - 2015, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

#include "tr_local.h"

#include <vector>

#define STB_DXT_IMPLEMENTATION
#include "utils/stb_dxt.h"

#define	DEFAULT_SIZE	16
#define FILE_HASH_SIZE	1024
#define	DLIGHT_SIZE		16
#define	FOG_S			256
#define	FOG_T			32

static image_t *hashTable[FILE_HASH_SIZE];

int		gl_filter_min = GL_LINEAR_MIPMAP_NEAREST;
int		gl_filter_max = GL_LINEAR;

textureMode_t modes[] = {
	{"GL_NEAREST", GL_NEAREST, GL_NEAREST},
	{"GL_LINEAR", GL_LINEAR, GL_LINEAR},
	{"GL_NEAREST_MIPMAP_NEAREST", GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST},
	{"GL_LINEAR_MIPMAP_NEAREST", GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR},
	{"GL_NEAREST_MIPMAP_LINEAR", GL_NEAREST_MIPMAP_LINEAR, GL_NEAREST},
	{"GL_LINEAR_MIPMAP_LINEAR", GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR}
};


// keeps IMGFLAG_2DMIPS images a little sharper than plain trilinear
#define MIPS2D_LOD_BIAS -0.5f

/*
=================
Pool and scratch
=================
*/
#define IMAGE_POOL_INITIAL_CAPACITY 1024
#define IMAGE_UPLOAD_SCRATCH_MIN    (64 * 1024 * 1024)
#define IMAGE_RESAMPLE_SCRATCH_MIN  (32 * 1024 * 1024)

typedef struct {
	byte	*buffer;
	size_t	size;
	qboolean worker;	// a predecode thread's own: plain malloc, grown quietly
} imageScratchBuffer_t;

typedef struct imageScratch_s {
	imageScratchBuffer_t upload;
	imageScratchBuffer_t resample;
	imageScratchBuffer_t mip;
	imageScratchBuffer_t compress;
	imageScratchBuffer_t convert;
} imageScratch_t;

static imageScratch_t s_imageScratch;

static byte* R_ImageScratchAlloc( imageScratchBuffer_t *scratch, size_t size )
{
	if ( scratch->size < size && scratch->worker ) {
		free( scratch->buffer );
		scratch->buffer = (byte *)malloc( size );
		scratch->size = size;
	}
	else if ( scratch->size < size ) 
	{
		ri.Printf(
			PRINT_ALL,
			S_COLOR_YELLOW "Resizing image scratch buffer from %.2f MB to %.2f MB\n",
			(float)scratch->size / (1024.0f * 1024.0f),
			(float)size / (1024.0f * 1024.0f)
		);

		if ( scratch->buffer )
			ri.Z_Free(scratch->buffer);

		scratch->buffer = (byte*)Z_Malloc( size, TAG_TEMP_IMAGE );
		scratch->size = size;
	}

	return scratch->buffer;
}

void R_InitImageScratch(void) 
{
	Com_Memset( &s_imageScratch, 0, sizeof(s_imageScratch) );
}

static void R_FreeScratch( imageScratchBuffer_t* scratch )
{
	if ( scratch->buffer )
		Z_Free(scratch->buffer);

	scratch->buffer = NULL;
	scratch->size = 0;
}

void R_DestroyImageScratch( void ) 
{
	R_FreeScratch( &s_imageScratch.upload );
	R_FreeScratch( &s_imageScratch.resample );
	R_FreeScratch( &s_imageScratch.mip );
	R_FreeScratch( &s_imageScratch.compress );
	R_FreeScratch( &s_imageScratch.convert );

	Com_Memset( &s_imageScratch, 0, sizeof(s_imageScratch) );
}

/*
images are kept on the GPU across map loads (the device and the library stay; a vid_restart drops all).
tr.images holds the images used by this load, in the order a load without kept images creates them;
kept ones not used yet follow at [tr.images.count, s_imagesTotal). A kept image is used again as it is
only when a new load would build the same thing: same name, same asked flags, read from a pk3, with the
texture settings and the file lookup unchanged. Anything else is loaded again or drops everything.
*/
static uint32_t		s_imagesTotal;
static int			s_imageLoadGen;
static unsigned int	s_keptKey;
static int			s_keptSearchIdentity;

static struct {
	image_t		**items;
	uint32_t	total;
	uint32_t	capacity;
} s_kept;

void R_InitImagesPool( void )
{
	s_imageLoadGen++;

	if ( s_kept.items ) {
		tr.images.items = s_kept.items;
		tr.images.capacity = s_kept.capacity;
		tr.images.count = 0;
		s_imagesTotal = s_kept.total;
		s_kept.items = NULL;
		return;
	}

    tr.images.capacity = IMAGE_POOL_INITIAL_CAPACITY;
    tr.images.count = 0;
	s_imagesTotal = 0;

    tr.images.items = (image_t**)Z_Malloc( sizeof(image_t*) * tr.images.capacity, TAG_IMAGE_T);
}

static void R_DestroyImagesPool( void )
{
	uint32_t i;

	for ( i = 0; i < s_imagesTotal; i++ ) {
		ri.Z_Free( tr.images.items[i] );
	}

	ri.Z_Free( tr.images.items );

	tr.images.items = NULL;
	tr.images.count = 0;
	tr.images.capacity = 0;
	s_imagesTotal = 0;
}

static void R_AddImageToPool(image_t *image)
{
    if (s_imagesTotal >= tr.images.capacity)
    {
        uint32_t new_capacity = tr.images.capacity * 2;

		ri.Printf( PRINT_DEVELOPER, S_COLOR_YELLOW "Resizing image pool from %u to %u entries\n", tr.images.capacity, new_capacity );

        image_t **new_items = (image_t**)Z_Malloc(sizeof(image_t*) * new_capacity, TAG_IMAGE_T);
		Com_Memset(new_items, 0, sizeof(*new_items) * new_capacity);

        Com_Memcpy( new_items, tr.images.items, sizeof(image_t*) * s_imagesTotal );

        ri.Z_Free(tr.images.items);

        tr.images.items = new_items;
        tr.images.capacity = new_capacity;
    }

	if ( tr.images.count < s_imagesTotal ) {
		image_t *kept = tr.images.items[tr.images.count];
		kept->index = s_imagesTotal;
		tr.images.items[s_imagesTotal] = kept;
	}

    image->index = tr.images.count;
    tr.images.items[tr.images.count++] = image;
	s_imagesTotal++;
}

void vk_alloc_image_descriptor( image_t *image )
{
	VkDescriptorSetAllocateInfo desc;

	desc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	desc.pNext = NULL;
	desc.descriptorPool = vk.descriptor_pool;
	desc.descriptorSetCount = 1;
	desc.pSetLayouts = &vk.set_layout_sampler;
	VK_CHECK( qvkAllocateDescriptorSets( vk.device, &desc, &image->descriptor_set ) );
}

// a kept image joins this load's images
static void R_UseKeptImage( image_t *image )
{
	image_t *other;

	if ( image->index < tr.images.count ) {
		image->loadGen = s_imageLoadGen;
		return;
	}

	other = tr.images.items[tr.images.count];
	tr.images.items[image->index] = other;
	other->index = image->index;
	tr.images.items[tr.images.count] = image;
	image->index = tr.images.count++;

	image->loadGen = s_imageLoadGen;

	if ( image->descriptor_set == VK_NULL_HANDLE && image->view != VK_NULL_HANDLE && vk.active ) {
		vk_alloc_image_descriptor( image );
		vk_update_descriptor_set( image, image->uploadMips > 1 ? qtrue : qfalse );
	}
}

static image_t *R_FindKeptImage( const char *name );

/*
=================
GetTextureMode
=================
*/
textureMode_t *GetTextureMode( const char *name )
{
	size_t i;

	for ( i = 0; i < ARRAY_LEN( modes ); i++ ) {
		if ( !Q_stricmp( modes[i].name, name ) ) {
			return &modes[i];
		}
	}

	return NULL;
}

void vk_texture_mode( const char *string, const qboolean init ) {
	const textureMode_t *mode;
	image_t		*img;
	uint32_t	i;

	mode = GetTextureMode( string );

	if ( mode == NULL ) {
		ri.Printf( PRINT_ALL, "bad texture filter name '%s'\n", string );
		return;
	}

	gl_filter_min = mode->minimize;
	gl_filter_max = mode->maximize;

	if( init ){
		r_textureMode->modified = qfalse; // no need to do this a seccond time in tr_cmds
		return;
	}

	if ( gl_filter_min == vk.samplers.filter_min && gl_filter_max == vk.samplers.filter_max ) {
		return;
	}

	vk_wait_idle();
	vk_destroy_samplers();

	vk.samplers.filter_min = gl_filter_min;
	vk.samplers.filter_max = gl_filter_max;
	vk_update_attachment_descriptors();
	for ( i = 0; i < tr.images.count; i++ ) {
		img = tr.images.items[i];
		if ( img->flags & IMGFLAG_MIPMAP ) {
			vk_update_descriptor_set( img, qtrue );
		}
	}
}

static int generateHashValue( const char *fname )
{
    uint32_t i = 0;
    int	hash = 0;

    while (fname[i] != '\0') {
        char letter = tolower(fname[i]);
        if (letter == '.') break;		// don't include extension
        if (letter == '\\') letter = '/';	// damn path names
        hash += (long)(letter) * (i + 119);
        i++;
    }
    hash &= (FILE_HASH_SIZE - 1);
    return hash;
}

size_t cstrlen( const char *str )
{
    const char *s;

    for (s = str; *s; ++s)
        ;
    return (s - str);
}

void vk_destroy_samplers( void )
{
	int i;

	for ( i = 0; i < vk.samplers.count; i++ ) {
		qvkDestroySampler( vk.device, vk.samplers.handle[i], NULL );
		memset( &vk.samplers.def[i], 0x0, sizeof( vk.samplers.def[i] ) );
		vk.samplers.handle[i] = VK_NULL_HANDLE;
	}

	vk.samplers.count = 0;
}

VkSampler vk_find_sampler( const Vk_Sampler_Def *def ) {
	VkSamplerAddressMode address_mode;
	VkSamplerCreateInfo desc;
	VkSampler sampler;
	VkFilter mag_filter;
	VkFilter min_filter;
	VkSamplerMipmapMode mipmap_mode;
	float maxLod;
	int i;

	// Look for sampler among existing samplers.
	for ( i = 0; i < vk.samplers.count; i++ ) {
		const Vk_Sampler_Def *cur_def = &vk.samplers.def[i];
		if( memcmp( cur_def, def, sizeof( *def ) ) == 0 )
		{
			return vk.samplers.handle[i];
		}
	}

	// Create new sampler.
	if (vk.samplers.count >= MAX_VK_SAMPLERS) {
		ri.Error(ERR_DROP, "vk_find_sampler: MAX_VK_SAMPLERS hit\n");
	}

	address_mode = def->address_mode;

	if (def->gl_mag_filter == GL_NEAREST) {
		mag_filter = VK_FILTER_NEAREST;
	}
	else if (def->gl_mag_filter == GL_LINEAR) {
		mag_filter = VK_FILTER_LINEAR;
	}
	else {
		ri.Error(ERR_FATAL, "vk_find_sampler: invalid gl_mag_filter");
		return VK_NULL_HANDLE;
	}

	maxLod = vk.maxLod;

	if (def->gl_min_filter == GL_NEAREST) {
		min_filter = VK_FILTER_NEAREST;
		mipmap_mode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		maxLod = 0.25f; // used to emulate OpenGL's GL_LINEAR/GL_NEAREST minification filter
	}
	else if (def->gl_min_filter == GL_LINEAR) {
		min_filter = VK_FILTER_LINEAR;
		mipmap_mode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		maxLod = 0.25f; // used to emulate OpenGL's GL_LINEAR/GL_NEAREST minification filter
	}
	else if (def->gl_min_filter == GL_NEAREST_MIPMAP_NEAREST) {
		min_filter = VK_FILTER_NEAREST;
		mipmap_mode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	}
	else if (def->gl_min_filter == GL_LINEAR_MIPMAP_NEAREST) {
		min_filter = VK_FILTER_LINEAR;
		mipmap_mode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	}
	else if (def->gl_min_filter == GL_NEAREST_MIPMAP_LINEAR) {
		min_filter = VK_FILTER_NEAREST;
		mipmap_mode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	}
	else if (def->gl_min_filter == GL_LINEAR_MIPMAP_LINEAR) {
		min_filter = VK_FILTER_LINEAR;
		mipmap_mode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	}
	else {
		ri.Error(ERR_FATAL, "vk_find_sampler: invalid gl_min_filter");
		return VK_NULL_HANDLE;
	}

	if (def->max_lod_1_0) {
		maxLod = 1.0f;
	}

	desc.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	desc.pNext = NULL;
	desc.flags = 0;
	desc.magFilter = mag_filter;
	desc.minFilter = min_filter;
	desc.mipmapMode = mipmap_mode;
	desc.addressModeU = address_mode;
	desc.addressModeV = address_mode;
	desc.addressModeW = address_mode;
	desc.mipLodBias = def->lodBias;

	if ( def->noAnisotropy || mipmap_mode == VK_SAMPLER_MIPMAP_MODE_NEAREST || mag_filter == VK_FILTER_NEAREST ) {
		desc.anisotropyEnable = VK_FALSE;
		desc.maxAnisotropy = 1.0f;
	}
	else {
		desc.anisotropyEnable = ( r_ext_texture_filter_anisotropic->integer && vk.samplerAnisotropy ) ? VK_TRUE : VK_FALSE;
		if ( desc.anisotropyEnable ) {
			desc.maxAnisotropy = MIN( r_ext_max_anisotropy->integer, vk.maxAnisotropy );
			if ( def->lowEnd ) {
				desc.maxAnisotropy = MIN( desc.maxAnisotropy, 2.0f );
			}
		}
	}

	desc.compareEnable = VK_FALSE;
	desc.compareOp = VK_COMPARE_OP_ALWAYS;
	desc.minLod = 0.0f;
	desc.maxLod = (maxLod == vk.maxLod) ? VK_LOD_CLAMP_NONE : maxLod;
	desc.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
	desc.unnormalizedCoordinates = VK_FALSE;
	VK_CHECK(qvkCreateSampler(vk.device, &desc, NULL, &sampler));
	VK_SET_OBJECT_NAME(sampler, va("image sampler %i", vk.samplers.count), VK_DEBUG_REPORT_OBJECT_TYPE_SAMPLER_EXT);

	vk.samplers.def[vk.samplers.count] = *def;
	vk.samplers.handle[vk.samplers.count] = sampler;
	vk.samplers.count++;

	return sampler;
}

uint32_t vk_find_memory_type_lazy( uint32_t memory_type_bits, VkMemoryPropertyFlags properties, 
	VkMemoryPropertyFlags *outprops ) {
    VkPhysicalDeviceMemoryProperties memory_properties;
    uint32_t i;

    qvkGetPhysicalDeviceMemoryProperties(vk.physical_device, &memory_properties);

    for (i = 0; i < memory_properties.memoryTypeCount; i++) {
        if ((memory_type_bits & (1 << i)) != 0 && (memory_properties.memoryTypes[i].propertyFlags & properties) == properties) {
            if (outprops) {
                *outprops = memory_properties.memoryTypes[i].propertyFlags;
            }
            return i;
        }
    }

    return ~0U;

}

uint32_t vk_find_memory_type( uint32_t memory_type_bits, VkMemoryPropertyFlags properties )
{
    VkPhysicalDeviceMemoryProperties memory_properties;
    uint32_t i;

    qvkGetPhysicalDeviceMemoryProperties(vk.physical_device, &memory_properties);

    for (i = 0; i < memory_properties.memoryTypeCount; i++) {
        if ((memory_type_bits & (1 << i)) != 0 &&
            (memory_properties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    ri.Error(ERR_FATAL, "Vulkan: failed to find matching memory type with requested properties");
    return ~0U;
}

static qboolean RawImage_HasAlpha( const byte *scan, const int numPixels )
{
	int i;

	if (!scan)
		return qtrue;

	for (i = 0; i < numPixels; i++)
	{
		if (scan[i * 4 + 3] != 255)
		{
			return qtrue;
		}
	}

	return qfalse;
}
#if 0
void vk_record_buffer_memory_barrier( VkCommandBuffer cb, VkBuffer buffer, VkDeviceSize size, VkDeviceSize offset,
	VkPipelineStageFlags src_stages, VkPipelineStageFlags dst_stages, 
	VkAccessFlags src_access, VkAccessFlags dst_access ) {

	VkBufferMemoryBarrier barrier;
	barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	barrier.pNext = NULL;
	barrier.srcAccessMask = src_access;
	barrier.dstAccessMask = dst_access;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer = buffer;
	barrier.offset = offset;
	barrier.size = size;

	qvkCmdPipelineBarrier(cb, src_stages, dst_stages, 0, 0, NULL, 1, &barrier, 0, NULL);
}
#endif
void vk_record_image_layout_transition( VkCommandBuffer cmdBuf, VkImage image, 
	VkImageAspectFlags image_aspect_flags, 
	VkImageLayout old_layout, VkImageLayout new_layout, uint32_t src_stage_override, uint32_t dst_stage_override )
{
	VkImageMemoryBarrier barrier;
	uint32_t src_stage, dst_stage;

	switch ( old_layout ) {
		case VK_IMAGE_LAYOUT_UNDEFINED:
			if ( src_stage_override != 0 )
				src_stage = src_stage_override;
			else
				src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
			barrier.srcAccessMask = VK_ACCESS_NONE;
			break;
		case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
			src_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			break;
		case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
			src_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			break;
		case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
			src_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
			barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
			break;
		case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
			src_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			barrier.srcAccessMask = VK_ACCESS_NONE;
			break;
		default:
			ri.Error( ERR_DROP, "unsupported old layout %i", old_layout );
			src_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
			barrier.srcAccessMask = VK_ACCESS_NONE;
			break;
	}

	switch ( new_layout ) {
		case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
			dst_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
			barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			break;
		case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
			dst_stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
			barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
			break;
		case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
			dst_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			barrier.dstAccessMask = VK_ACCESS_NONE;
			break;
		case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
			dst_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			break;
		case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
			dst_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			break;
		case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
			dst_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
			break;
		default:
			ri.Error( ERR_DROP, "unsupported new layout %i", new_layout);
			dst_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
			barrier.dstAccessMask = VK_ACCESS_NONE;
			break;
	}

	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.pNext = NULL;
	//barrier.srcAccessMask = src_access_flags;
	//barrier.dstAccessMask = dst_access_flags;
	barrier.oldLayout = old_layout;
	barrier.newLayout = new_layout;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = image_aspect_flags;
	barrier.subresourceRange.baseMipLevel = 0;
	barrier.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
	barrier.subresourceRange.baseArrayLayer = 0;
	barrier.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;


	qvkCmdPipelineBarrier(cmdBuf, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &barrier);
}

// upload data a predecode thread built from a decoded file
typedef struct {
	int		flags, width, height;
	unsigned key;
	int		format, baseWidth, baseHeight, mips, size;
} imagePrepared_t;

static const byte *s_preparedPic;	// the pic R_FindImageFile is creating from, as its loader returned it
static imagePrepared_t *R_TakePreparedUpload( image_t *image, byte *pic );

void vk_upload_image( image_t *image, byte *pic ) {

	Image_Upload_Data upload_data;
	int w, h;

	const int oldFormat = image->internalFormat;
	const qboolean hadStorage = (qboolean)( image->handle != VK_NULL_HANDLE && image->view != VK_NULL_HANDLE && image->descriptor_set != VK_NULL_HANDLE );

	imagePrepared_t *prepared = R_TakePreparedUpload( image, pic );
	if ( prepared ) {
		image->internalFormat = prepared->format;
		upload_data.base_level_width = prepared->baseWidth;
		upload_data.base_level_height = prepared->baseHeight;
		upload_data.mip_levels = prepared->mips;
		upload_data.buffer_size = prepared->size;
		upload_data.buffer = (byte *)( prepared + 1 );
	} else {
		vk_generate_image_upload_data( image, pic, &upload_data );
	}

	w = upload_data.base_level_width;
	h = upload_data.base_level_height;

	if ( hadStorage && oldFormat == image->internalFormat && image->uploadWidth == (uint32_t)w && image->uploadHeight == (uint32_t)h
		&& image->uploadMips == upload_data.mip_levels ) {
		// a kept image of the same shape: new pixels into the old storage
		vk_update_descriptor_set( image, upload_data.mip_levels > 1 ? qtrue : qfalse );
		vk_upload_image_data( image, 0, 0, w, h, upload_data.mip_levels, upload_data.buffer, upload_data.buffer_size, qtrue );
		free( prepared );
		return;
	}

	image->uploadWidth = w;
	image->uploadHeight = h;
	image->uploadMips = upload_data.mip_levels;

	vk_create_image( image, w, h, upload_data.mip_levels );
	vk_upload_image_data( image, 0, 0, w, h, upload_data.mip_levels, upload_data.buffer, upload_data.buffer_size, qfalse );
	free( prepared );

	//ri.Hunk_FreeTempMemory( upload_data.buffer );
	//upload_data.buffer = NULL;
}

static int R_CalcUploadSize(
	int width,
	int height,
	qboolean mipmap,
	qboolean compressed,
	int bytesPerPixel)
{
	int total = 0;

	while (1)
	{
		if (compressed)
			total += rygCompressedSize(width, height);
		else
			total += width * height * bytesPerPixel;

		if (!mipmap || (width == 1 && height == 1))
			break;

		width >>= 1;
		height >>= 1;

		if (width < 1) width = 1;
		if (height < 1) height = 1;
	}

	return total;
}

// image is only described, so a predecode thread can run this with a scratch of its own
static void vk_generate_upload( imgFlags_t flags, int imageWidth, int imageHeight, int *internalFormat, qboolean mapLoading,
	imageScratch_t *scratch, byte *data, Image_Upload_Data *upload_data )
{
	qboolean mipmap = (flags & IMGFLAG_MIPMAP) ? qtrue : qfalse;
	qboolean picmip = (flags & IMGFLAG_PICMIP) ? qtrue : qfalse;
	qboolean genMips = ( mipmap || (flags & IMGFLAG_2DMIPS) ) ? qtrue : qfalse;

	byte* resampled_buffer = NULL;
	byte* compressed_buffer = NULL;
	byte* mip_buffer = NULL;

	int scaled_width, scaled_height;
	int width = imageWidth;
	int height = imageHeight;

	int mip_level_size;
	int miplevel;

	qboolean compressed = qfalse;
	int bytesPerPixel = 4;
	int write_offset = 0;

	if (flags & IMGFLAG_NOSCALE) {
		scaled_width = width;
		scaled_height = height;
	}
	else {
		for (scaled_width = 1; scaled_width < width; scaled_width <<= 1);
		for (scaled_height = 1; scaled_height < height; scaled_height <<= 1);

		if (r_roundImagesDown->integer && scaled_width > width)
			scaled_width >>= 1;

		if (r_roundImagesDown->integer && scaled_height > height)
			scaled_height >>= 1;
	}

	if (picmip && (mapLoading || r_nomip->integer == 0)) {
		scaled_width >>= r_picmip->integer;
		scaled_height >>= r_picmip->integer;
	}

	if (scaled_width < 1)
		scaled_width = 1;

	if (scaled_height < 1)
		scaled_height = 1;

	if (!(flags & IMGFLAG_LIGHTMAP)) {
		while (scaled_width > glConfig.maxTextureSize || scaled_height > glConfig.maxTextureSize) {
			scaled_width >>= 1;
			scaled_height >>= 1;
		}
	}

	upload_data->base_level_width = scaled_width;
	upload_data->base_level_height = scaled_height;

	if (r_texturebits->integer > 16 || r_texturebits->integer == 0 || (flags & IMGFLAG_LIGHTMAP)) {
		if (!vk.compressed_format || (flags & IMGFLAG_NO_COMPRESSION)) {
			*internalFormat = VK_FORMAT_R8G8B8A8_UNORM;
		}
		else {
			*internalFormat = vk.compressed_format;
			compressed = qtrue;
		}
	}
	else {
		qboolean has_alpha = RawImage_HasAlpha(data, width * height);

		*internalFormat = has_alpha ?
			VK_FORMAT_B4G4R4A4_UNORM_PACK16 :
			VK_FORMAT_A1R5G5B5_UNORM_PACK16;

		// the buffer stays 4 bytes a pixel, vk_resample_image_data packs it on upload
	}

	upload_data->buffer_size = R_CalcUploadSize(
		scaled_width,
		scaled_height,
		genMips,
		compressed,
		bytesPerPixel);

	upload_data->buffer = R_ImageScratchAlloc(
		&scratch->upload,
		scratch->upload.worker ? upload_data->buffer_size : MAX(upload_data->buffer_size, IMAGE_UPLOAD_SCRATCH_MIN)
	);

	if (data == NULL) {
		Com_Memset(upload_data->buffer, 0, upload_data->buffer_size);
		upload_data->mip_levels = 1;
		return;
	}

	if ((scaled_width != width || scaled_height != height) && data) {
		resampled_buffer = R_ImageScratchAlloc(
			&scratch->resample,
			scratch->resample.worker ? scaled_width * scaled_height * 4 : MAX(scaled_width * scaled_height * 4, IMAGE_RESAMPLE_SCRATCH_MIN)
		);

		ResampleTexture((unsigned*)data, width, height, (unsigned*)resampled_buffer, scaled_width, scaled_height);

		mip_buffer = resampled_buffer;
	}
	else {
		mip_buffer = R_ImageScratchAlloc(
			&scratch->mip,
			scaled_width * scaled_height * 4
		);

		Com_Memcpy(mip_buffer, data, scaled_width * scaled_height * 4);
	}

	width = scaled_width;
	height = scaled_height;

	if (flags & IMGFLAG_COLORSHIFT) {
		byte* p = mip_buffer;
		int i, n = width * height;

		for (i = 0; i < n; i++, p += 4)
			R_ColorShiftLightingBytes(p, p, qfalse);
	}

	while (width > scaled_width || height > scaled_height) {
		R_MipMap(mip_buffer, mip_buffer, width, height);

		width >>= 1;
		if (width < 1)
			width = 1;

		height >>= 1;
		if (height < 1)
			height = 1;
	}

	if (!(flags & IMGFLAG_NOLIGHTSCALE)) {
		R_LightScaleTexture(mip_buffer, scaled_width, scaled_height, mipmap ? qfalse : qtrue);
	}

	if (compressed) {
		mip_level_size = rygCompressedSize(scaled_width, scaled_height);

		compressed_buffer = R_ImageScratchAlloc(
			&scratch->compress,
			mip_level_size
		);

		rygCompress(compressed_buffer, mip_buffer, scaled_width, scaled_height);

		Com_Memcpy(&upload_data->buffer[write_offset], compressed_buffer, mip_level_size);
	}
	else {
		mip_level_size = scaled_width * scaled_height * bytesPerPixel;

		Com_Memcpy(&upload_data->buffer[write_offset], mip_buffer, mip_level_size);
	}

	write_offset += mip_level_size;

	miplevel = 0;

	if (genMips) {
		while (scaled_width > 1 || scaled_height > 1) {
			R_MipMap(mip_buffer, mip_buffer, scaled_width, scaled_height);

			scaled_width >>= 1;
			if (scaled_width < 1)
				scaled_width = 1;

			scaled_height >>= 1;
			if (scaled_height < 1)
				scaled_height = 1;

			miplevel++;

			if (r_colorMipLevels->integer && mipmap) {
				R_BlendOverTexture(mip_buffer, scaled_width * scaled_height, miplevel);
			}

			if (compressed) {
				mip_level_size = rygCompressedSize(scaled_width, scaled_height);

				rygCompress(compressed_buffer, mip_buffer, scaled_width, scaled_height);

				Com_Memcpy(&upload_data->buffer[write_offset], compressed_buffer, mip_level_size);
			}
			else {
				mip_level_size = scaled_width * scaled_height * bytesPerPixel;

				Com_Memcpy(&upload_data->buffer[write_offset], mip_buffer, mip_level_size);
			}

			write_offset += mip_level_size;

			if (scaled_width == 1 && scaled_height == 1)
				break;
		}
	}

	upload_data->buffer_size = write_offset;
	upload_data->mip_levels = miplevel + 1;
}

void vk_generate_image_upload_data(image_t* image, byte* data, Image_Upload_Data* upload_data)
{
	vk_generate_upload( image->flags, image->width, image->height, &image->internalFormat, tr.mapLoading, &s_imageScratch, data, upload_data );
}

/*
uploads made outside a frame are copied into the staging buffer back to back and sent in batches. There are two
slots, each with half of the buffer: a full slot is submitted without waiting while the other one is filled, and a
slot's fence is waited on only before it is reused. Everything is flushed and waited for when a frame begins, and
before an image is destroyed or the buffer replaced
*/
typedef struct {
	VkCommandBuffer	cmd;
	VkFence			fence;
	qboolean		pending;
	VkDeviceSize	offset;
} uploadSlot_t;
static uploadSlot_t s_slot[2];
static int s_cur;

static void vk_wait_upload_slot( uploadSlot_t *u )
{
	VkResult res;

	if ( !u->pending ) {
		return;
	}
	res = qvkWaitForFences( vk.device, 1, &u->fence, VK_TRUE, 5 * 1000000000ULL );
	if ( res == VK_ERROR_DEVICE_LOST ) {
		vk_set_device_lost( __func__ );
	} else if ( res != VK_SUCCESS ) {
		ri.Error( ERR_FATAL, "Vulkan: texture upload failed with %s", vk_result_string( res ) );
	}
	qvkResetFences( vk.device, 1, &u->fence );
	qvkFreeCommandBuffers( vk.device, vk.command_pool, 1, &u->cmd );
	u->cmd = VK_NULL_HANDLE;
	u->pending = qfalse;
}

static void vk_submit_upload_slot( uploadSlot_t *u )
{
	VkSubmitInfo submit_info;
	VkResult res;

	if ( u->cmd == VK_NULL_HANDLE || u->pending ) {
		return;
	}
	VK_CHECK( qvkEndCommandBuffer( u->cmd ) );
	if ( vk.deviceLost ) {
		qvkFreeCommandBuffers( vk.device, vk.command_pool, 1, &u->cmd );
		u->cmd = VK_NULL_HANDLE;
		return;
	}
	Com_Memset( &submit_info, 0, sizeof( submit_info ) );
	submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit_info.commandBufferCount = 1;
	submit_info.pCommandBuffers = &u->cmd;
	res = qvkQueueSubmit( vk.queue, 1, &submit_info, u->fence );
	if ( res == VK_ERROR_DEVICE_LOST ) {
		vk_set_device_lost( __func__ );
	} else if ( res != VK_SUCCESS ) {
		ri.Error( ERR_FATAL, "Vulkan: texture upload failed with %s", vk_result_string( res ) );
	}
	u->pending = res == VK_SUCCESS ? qtrue : qfalse;
	if ( !u->pending ) {
		qvkFreeCommandBuffers( vk.device, vk.command_pool, 1, &u->cmd );
		u->cmd = VK_NULL_HANDLE;
	}
}

void vk_flush_upload_batch( void )
{
	vk_submit_upload_slot( &s_slot[s_cur] );
	vk_wait_upload_slot( &s_slot[s_cur ^ 1] );
	vk_wait_upload_slot( &s_slot[s_cur] );
	s_slot[0].offset = s_slot[1].offset = 0;
}

static uploadSlot_t *vk_open_upload_slot( void )
{
	uploadSlot_t *u = &s_slot[s_cur];

	if ( u->cmd == VK_NULL_HANDLE ) {
		if ( u->fence == VK_NULL_HANDLE ) {
			VkFenceCreateInfo fence_info;
			Com_Memset( &fence_info, 0, sizeof( fence_info ) );
			fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
			VK_CHECK( qvkCreateFence( vk.device, &fence_info, NULL, &u->fence ) );
		}
		u->cmd = vk_begin_command_buffer();
		u->offset = 0;
	}
	return u;
}

void vk_clean_staging_buffer( void )
{
	vk_flush_upload_batch();
	for ( int k = 0; k < 2; k++ ) {
		if ( s_slot[k].fence != VK_NULL_HANDLE ) {
			qvkDestroyFence( vk.device, s_slot[k].fence, NULL );
			s_slot[k].fence = VK_NULL_HANDLE;
		}
	}
	s_cur = 0;

	if ( vk.staging_buffer.handle != VK_NULL_HANDLE ) {
		VK_DESTROY_BUFFER( vk.device, vk.staging_buffer.handle );
		vk.staging_buffer.handle = VK_NULL_HANDLE;
	}
	if ( vk.staging_buffer.memory != VK_NULL_HANDLE ) {
		VK_FREE_MEMORY( vk.device, vk.staging_buffer.memory );
		vk.staging_buffer.memory = VK_NULL_HANDLE;
	}

	vk.staging_buffer.ptr = NULL;
	vk.staging_buffer.size = 0;
#ifdef USE_UPLOAD_QUEUE
	vk.staging_buffer.offset = 0;
#endif
}

#ifdef USE_UPLOAD_QUEUE
static qboolean vk_wait_staging_buffer( void )
{
	if ( vk.aux_fence_wait ) {
		VkResult res = qvkWaitForFences( vk.device, 1, &vk.aux_fence, VK_TRUE, 5 * 1000000000ULL );

		if ( res != VK_SUCCESS ) {
			ri.Error( ERR_FATAL, "vkWaitForFences() failed with %s at %s", vk_result_string( res ), __func__ );
		}
		qvkResetFences( vk.device, 1, &vk.aux_fence );
		VK_CHECK( qvkResetCommandBuffer( vk.staging_command_buffer, 0 ) );
		vk.staging_buffer.offset = 0; // FIXME: is this correct?
		vk.aux_fence_wait = qfalse;
		return qtrue;
	} else {
		return qfalse;
	}
}


void vk_flush_staging_buffer( qboolean final )
{
	const VkPipelineStageFlags wait_dst_stage_mask = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
	VkSemaphore waits;
	VkSubmitInfo submit_info;
	VkResult res;

	if ( vk.staging_buffer.offset == 0 ) {
		return;
	}

	//ri.Printf( PRINT_WARNING, S_COLOR_CYAN ">>> flush %i bytes (final=%i)<<<\n", (int)vk.staging_buffer.offset, final );

	vk.staging_buffer.offset = 0;

	VK_CHECK( qvkEndCommandBuffer( vk.staging_command_buffer ) );

	submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit_info.pNext = NULL;

	if ( vk.rendering_finished != VK_NULL_HANDLE ) {
		// first call after previous queue submission?
		waits = vk.rendering_finished;
		vk.rendering_finished = VK_NULL_HANDLE;
		submit_info.waitSemaphoreCount = 1;
		submit_info.pWaitSemaphores = &waits;
		submit_info.pWaitDstStageMask = &wait_dst_stage_mask;
	} else {
		submit_info.waitSemaphoreCount = 0;
		submit_info.pWaitSemaphores = NULL;
		submit_info.pWaitDstStageMask = NULL;
	}

	submit_info.commandBufferCount = 1;
	submit_info.pCommandBuffers = &vk.staging_command_buffer;

	if ( vk.image_uploaded != VK_NULL_HANDLE ) {
		ri.Error( ERR_FATAL, "Vulkan: incorrect state during image upload" );
	}
	if ( final ) {
		// final submission before recording
		submit_info.signalSemaphoreCount = 1;
		submit_info.pSignalSemaphores = &vk.image_uploaded2;
		vk.image_uploaded = vk.image_uploaded2;
		VK_CHECK( qvkQueueSubmit( vk.queue, 1, &submit_info, vk.aux_fence ) );
		vk.aux_fence_wait = qtrue;
	} else {
		// if submission before another upload then do explicit wait
		submit_info.signalSemaphoreCount = 0;
		submit_info.pSignalSemaphores = NULL;
		VK_CHECK( qvkQueueSubmit( vk.queue, 1, &submit_info, vk.aux_fence ) );
		res = qvkWaitForFences( vk.device, 1, &vk.aux_fence, VK_TRUE, 5 * 1000000000ULL );
		if ( res != VK_SUCCESS ) {
			ri.Error( ERR_FATAL, "vkWaitForFences() failed with %s at %s", vk_result_string( res ), __func__ );
		}
		qvkResetFences( vk.device, 1, &vk.aux_fence );
		VK_CHECK( qvkResetCommandBuffer( vk.staging_command_buffer, 0 ) );
	}
}
#endif // USE_UPLOAD_QUEUE

void vk_alloc_staging_buffer( VkDeviceSize size )
{
	VkBufferCreateInfo buffer_desc;
	VkMemoryRequirements memory_requirements;
	VkMemoryAllocateInfo alloc_info;
	uint32_t memory_type;
	void *data;

	vk_clean_staging_buffer();

	vk.staging_buffer.size = MAX( size, STAGING_BUFFER_SIZE  );
	vk.staging_buffer.size = PAD( vk.staging_buffer.size, 1024 * 1024 );

	buffer_desc.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer_desc.pNext = NULL;
	buffer_desc.flags = 0;
	buffer_desc.size = vk.staging_buffer.size;
	buffer_desc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	buffer_desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	buffer_desc.queueFamilyIndexCount = 0;
	buffer_desc.pQueueFamilyIndices = NULL;
	VK_CREATE_BUFFER(vk.device, &buffer_desc, &vk.staging_buffer.handle, "main staging buffer" );

	qvkGetBufferMemoryRequirements( vk.device, vk.staging_buffer.handle, &memory_requirements );

	memory_type = vk_find_memory_type(memory_requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

	alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc_info.pNext = NULL;
	alloc_info.allocationSize = memory_requirements.size;
	alloc_info.memoryTypeIndex = memory_type;

    VK_ALLOCATE_MEMORY_CHECK(vk.device, &alloc_info, &vk.staging_buffer.memory, "main staging memory");
	VK_CHECK(qvkBindBufferMemory(vk.device, vk.staging_buffer.handle, vk.staging_buffer.memory, 0));

	VK_CHECK(qvkMapMemory(vk.device, vk.staging_buffer.memory, 0, VK_WHOLE_SIZE, 0, &data));
	vk.staging_buffer.ptr = (byte*)data;
#ifdef USE_UPLOAD_QUEUE
	vk.staging_buffer.offset = 0;
#endif
	VK_SET_OBJECT_NAME(vk.staging_buffer.handle, "staging buffer", VK_DEBUG_REPORT_OBJECT_TYPE_BUFFER_EXT);
	VK_SET_OBJECT_NAME(vk.staging_buffer.memory, "staging buffer memory", VK_DEBUG_REPORT_OBJECT_TYPE_DEVICE_MEMORY_EXT);
}

static byte *vk_resample_image_data( const int target_format, byte *data, const int data_size, int *bytes_per_pixel ) {
	byte		*buffer;
	uint16_t	*p;
	int			i, n;

	switch ( target_format ) {
	case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
		buffer = R_ImageScratchAlloc( &s_imageScratch.convert, data_size / 2 );
		p = (uint16_t*)buffer;
		for ( i = 0; i < data_size; i += 4, p++ ) {
			byte r = data[i + 0];
			byte g = data[i + 1];
			byte b = data[i + 2];
			byte a = data[i + 3];
			*p = (uint32_t)((a / 255.0) * 15.0 + 0.5) |
				((uint32_t)((r / 255.0) * 15.0 + 0.5) << 4) |
				((uint32_t)((g / 255.0) * 15.0 + 0.5) << 8) |
				((uint32_t)((b / 255.0) * 15.0 + 0.5) << 12);
		}
		*bytes_per_pixel = 2;
		return buffer; // must be freed after upload!

	case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
		buffer = R_ImageScratchAlloc( &s_imageScratch.convert, data_size / 2 );
		p = (uint16_t*)buffer;
		for ( i = 0; i < data_size; i += 4, p++ ) {
			byte r = data[i + 0];
			byte g = data[i + 1];
			byte b = data[i + 2];
			*p = (uint32_t)((b / 255.0) * 31.0 + 0.5) |
				((uint32_t)((g / 255.0) * 31.0 + 0.5) << 5) |
				((uint32_t)((r / 255.0) * 31.0 + 0.5) << 10) |
				(1 << 15);
		}
		*bytes_per_pixel = 2;
		return buffer; // must be freed after upload!

	case VK_FORMAT_B8G8R8A8_UNORM:
		buffer = R_ImageScratchAlloc(&s_imageScratch.convert, data_size / 2);
		for ( i = 0; i < data_size; i += 4 ) {
			buffer[i + 0] = data[i + 2];
			buffer[i + 1] = data[i + 1];
			buffer[i + 2] = data[i + 0];
			buffer[i + 3] = data[i + 3];
		}
		*bytes_per_pixel = 4;
		return buffer;

	case VK_FORMAT_R8G8B8_UNORM: {
		buffer = R_ImageScratchAlloc(&s_imageScratch.convert, data_size / 2);
		for ( i = 0, n = 0; i < data_size; i += 4, n += 3 ) {
			buffer[n + 0] = data[i + 0];
			buffer[n + 1] = data[i + 1];
			buffer[n + 2] = data[i + 2];
		}
		*bytes_per_pixel = 3;
		return buffer;
	}

	default:
		*bytes_per_pixel = 4;
		return data;
	}
}

//static int batch_by_format = 0;

void vk_upload_image_data( image_t *image, int x, int y, int width, 
	int height, int mipmaps, byte *pixels, int size, qboolean update )
{
	VkCommandBuffer command_buffer;
	VkBufferImageCopy regions[16];
	VkBufferImageCopy region;

	byte *buf;
	int n, mip_level_size;
	qboolean compressed = qfalse;

	int num_regions = 0;
	int buffer_size = 0;

	if ( image->internalFormat == VK_FORMAT_BC3_UNORM_BLOCK ) {
		compressed = qtrue;
		buf = pixels;
	}
	else {
		buf = vk_resample_image_data( image->internalFormat, pixels, size, &n /*bpp*/ );
	}

	//if ( batch_by_format != image->internalFormat )
	//{
	//	vk_flush_staging_command_buffer();
	//	batch_by_format = image->internalFormat;
	//}

	while (qtrue) {
		Com_Memset(&region, 0, sizeof(region));
		region.bufferOffset = buffer_size;
		region.bufferRowLength = 0;
		region.bufferImageHeight = 0;
		region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.imageSubresource.mipLevel = num_regions;
		region.imageSubresource.baseArrayLayer = 0;
		region.imageSubresource.layerCount = 1;
		region.imageOffset.x = x;
		region.imageOffset.y = y;
		region.imageOffset.z = 0;
		region.imageExtent.width = width;
		region.imageExtent.height = height;
		region.imageExtent.depth = 1;

		regions[num_regions] = region;
		num_regions++;

		if ( compressed )
			mip_level_size = rygCompressedSize(width, height);
		else
			mip_level_size = width * height * n;

		buffer_size += mip_level_size;

		if ( num_regions >= mipmaps || (width == 1 && height == 1) || num_regions >= ARRAY_LEN( regions ) )
			break;

		x >>= 1;
		y >>= 1;

		width >>= 1;
		if (width < 1) width = 1;

		height >>= 1;
		if (height < 1) height = 1;
	}

#ifdef USE_UPLOAD_QUEUE
	if ( vk_wait_staging_buffer() ) {
		// wait for vkQueueSubmit() completion before new upload
	}

	if ( compressed ) {
		vk.staging_buffer.offset = PAD(vk.staging_buffer.offset, 16);
	}

	if ( vk.staging_buffer.size - vk.staging_buffer.offset < buffer_size ) {
		// try to flush staging buffer and reset offset
		vk_flush_staging_buffer( qfalse );
	}

	if ( vk.staging_buffer.size /* - vk_world.staging_buffer_offset */ < buffer_size ) {
		// if still not enough - reallocate staging buffer
		vk_alloc_staging_buffer( buffer_size );
	}

	for ( n = 0; n < num_regions; n++ ) {
		regions[n].bufferOffset += vk.staging_buffer.offset;
	}

	Com_Memcpy( vk.staging_buffer.ptr + vk.staging_buffer.offset, buf, buffer_size );

	if ( vk.staging_buffer.offset == 0 ) {
		VkCommandBufferBeginInfo begin_info;
		begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		begin_info.pNext = NULL;
		begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		begin_info.pInheritanceInfo = NULL;
		VK_CHECK( qvkBeginCommandBuffer( vk.staging_command_buffer, &begin_info ) );
	}

	//ri.Printf( PRINT_WARNING, "batch @%6i + %i %s \n", (int)vk.staging_buffer.offset, (int)buffer_size, image->imgName );
	vk.staging_buffer.offset += buffer_size;

	command_buffer = vk.staging_command_buffer;

	if ( update ) {
		vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, 
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0 );
	} else {
		vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, 
			VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_HOST_BIT, 0 );
	}

	qvkCmdCopyBufferToImage( command_buffer, vk.staging_buffer.handle, image->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_regions, regions );

	// final transition after upload comleted
	vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 0 );
#else
	// inside a frame the draws recorded so far may use this image, so it goes up at once
	if ( !vk.frame_count ) {
		uploadSlot_t *u;
		VkDeviceSize half, offset;

		if ( 2 * buffer_size > vk.staging_buffer.size ) {
			vk_alloc_staging_buffer( 2 * buffer_size );
		}
		half = ( vk.staging_buffer.size / 2 ) & ~(VkDeviceSize)15;
		u = &s_slot[s_cur];
		offset = PAD( u->offset, 16 );
		if ( u->cmd != VK_NULL_HANDLE && offset + buffer_size > half ) {
			vk_submit_upload_slot( u );
			s_cur ^= 1;
			u = &s_slot[s_cur];
			offset = 0;
		}
		vk_wait_upload_slot( u );	// its half of the staging buffer may still be read by the GPU
		u = vk_open_upload_slot();
		offset = PAD( u->offset, 16 );

		Com_Memcpy( vk.staging_buffer.ptr + s_cur * half + offset, buf, buffer_size );
		for ( n = 0; n < num_regions; n++ ) {
			regions[n].bufferOffset += s_cur * half + offset;
		}

		command_buffer = u->cmd;
		if ( update ) {
			vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0 );
		} else {
			vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_HOST_BIT, 0 );
		}
		qvkCmdCopyBufferToImage( command_buffer, vk.staging_buffer.handle, image->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_regions, regions );
		vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 0 );
		u->offset = offset + buffer_size;
		return;
	}

	vk_flush_upload_batch();

	if ( vk.staging_buffer.size < buffer_size ) {
		vk_alloc_staging_buffer( buffer_size );
	}

	Com_Memcpy( vk.staging_buffer.ptr, buf, buffer_size );

	command_buffer = vk_begin_command_buffer();
	// record_buffer_memory_barrier( command_buffer, vk_world.staging_buffer, VK_WHOLE_SIZE, 0, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT );
	if ( update ) {
		vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0 );
	} else {
		vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_HOST_BIT, 0 );
	}
	qvkCmdCopyBufferToImage( command_buffer, vk.staging_buffer.handle, image->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_regions, regions );
	vk_record_image_layout_transition( command_buffer, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 0 );
	vk_end_command_buffer( command_buffer, __func__ );
#endif

	// this is not ok?
	if ( buf != pixels ) {
		//ri.Hunk_FreeTempMemory( buf );
	}
}

/*
image memory: images are placed in large chunks. Ranges of images freed at a level load end are reused first-fit
before a chunk grows at its end; a chunk left empty is released. A range given up while frames may still read it
(an image built again during play) waits in s_pendingFree until the device is idle.
*/
struct memRange_t {
	int			chunk;
	uint32_t	offset, size;
};

static std::vector<memRange_t> s_chunkFree[MAX_IMAGE_CHUNKS];	// per chunk, sorted, below chunk->used
static std::vector<memRange_t> s_pendingFree;

static void vk_destroy_image_resources( VkImage *image, VkImageView *imageView );

void vk_reset_image_memory( void ) {
	int i;

	for ( i = 0; i < MAX_IMAGE_CHUNKS; i++ ) {
		s_chunkFree[i].clear();
	}
	s_pendingFree.clear();
}

static void R_ChunkRangeFree( const memRange_t &r ) {
	ImageChunk_t *chunk = &vk_world.image_chunks[r.chunk];
	std::vector<memRange_t> &fl = s_chunkFree[r.chunk];
	size_t i;

	if ( --chunk->items == 0 ) {
		fl.clear();
		chunk->used = 0;
		return;
	}

	for ( i = 0; i < fl.size() && fl[i].offset < r.offset; i++ )
		;
	fl.insert( fl.begin() + i, r );
	if ( i + 1 < fl.size() && fl[i].offset + fl[i].size == fl[i + 1].offset ) {
		fl[i].size += fl[i + 1].size;
		fl.erase( fl.begin() + i + 1 );
	}
	if ( i > 0 && fl[i - 1].offset + fl[i - 1].size == fl[i].offset ) {
		fl[i - 1].size += fl[i].size;
		fl.erase( fl.begin() + i );
	}
	if ( !fl.empty() && fl.back().offset + fl.back().size == chunk->used ) {
		chunk->used = fl.back().offset;
		fl.pop_back();
	}
}

// first fit in the freed ranges, then at the end of a chunk
static qboolean R_ChunkRangeAlloc( VkDeviceSize size, VkDeviceSize alignment, memRange_t *out ) {
	int c;
	size_t i;

	for ( c = 0; c < vk_world.num_image_chunks; c++ ) {
		ImageChunk_t *chunk = &vk_world.image_chunks[c];
		std::vector<memRange_t> &fl = s_chunkFree[c];

		if ( chunk->memory == VK_NULL_HANDLE ) {
			continue;
		}
		for ( i = 0; i < fl.size(); i++ ) {
			const VkDeviceSize offset = PAD( (VkDeviceSize)fl[i].offset, alignment );
			const VkDeviceSize end = (VkDeviceSize)fl[i].offset + fl[i].size;

			if ( offset + size > end ) {
				continue;
			}
			out->chunk = c;
			out->offset = (uint32_t)offset;
			out->size = (uint32_t)size;
			if ( offset + size < end ) {
				memRange_t rest = { c, (uint32_t)( offset + size ), (uint32_t)( end - offset - size ) };
				fl.insert( fl.begin() + i + 1, rest );
			}
			if ( offset > fl[i].offset ) {
				fl[i].size = (uint32_t)( offset - fl[i].offset );
			} else {
				fl.erase( fl.begin() + i );
			}
			chunk->items++;
			return qtrue;
		}
		{
			const VkDeviceSize offset = PAD( (VkDeviceSize)chunk->used, alignment );

			if ( offset + size <= chunk->size ) {
				if ( offset > chunk->used ) {
					memRange_t pad = { c, chunk->used, (uint32_t)( offset - chunk->used ) };
					fl.push_back( pad );
				}
				out->chunk = c;
				out->offset = (uint32_t)offset;
				out->size = (uint32_t)size;
				chunk->used = (uint32_t)( offset + size );
				chunk->items++;
				return qtrue;
			}
		}
	}
	return qfalse;
}

static uint64_t R_ImageChunksTotal( void ) {
	uint64_t total = 0;
	int i;

	for ( i = 0; i < vk_world.num_image_chunks; i++ ) {
		total += vk_world.image_chunks[i].size;
	}
	return total;
}

// a new chunk of this size would go past what the driver says the game can use without spilling
static qboolean R_ChunkOverBudget( VkDeviceSize size, uint32_t memoryType ) {
	VkPhysicalDeviceMemoryProperties2 props2;
	VkPhysicalDeviceMemoryBudgetPropertiesEXT budget;
	uint32_t heap;

	Com_Memset( &budget, 0, sizeof( budget ) );
	budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
	Com_Memset( &props2, 0, sizeof( props2 ) );
	props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
	props2.pNext = vk.memoryBudget ? &budget : NULL;
	if ( vk.memoryBudget ) {
		qvkGetPhysicalDeviceMemoryProperties2KHR( vk.physical_device, &props2 );
	} else {
		qvkGetPhysicalDeviceMemoryProperties( vk.physical_device, &props2.memoryProperties );
	}
	heap = props2.memoryProperties.memoryTypes[memoryType].heapIndex;
	if ( vk.memoryBudget && budget.heapBudget[heap] ) {
		return (qboolean)( budget.heapUsage[heap] + size > budget.heapBudget[heap] );
	}
	// without the extension only the images are counted
	return (qboolean)( R_ImageChunksTotal() + size > props2.memoryProperties.memoryHeaps[heap].size / 10 * 8 );
}

// kept images this load has not asked for: nothing has drawn with them since the last shutdown waited for the device
static int R_FreeUnusedKeptImages( uint64_t *bytes ) {
	int n = 0;
	uint32_t i;

	for ( i = tr.images.count; i < s_imagesTotal; i++ ) {
		image_t *img = tr.images.items[i];
		image_t **link;

		for ( link = &hashTable[generateHashValue( img->imgName )]; *link; link = &( *link )->next ) {
			if ( *link == img ) {
				*link = img->next;
				break;
			}
		}
		vk_destroy_image_resources( &img->handle, &img->view );
		if ( img->memSize ) {
			const memRange_t r = { img->memChunk, img->memOffset, img->memSize };
			R_ChunkRangeFree( r );
			*bytes += img->memSize;
		}
		tr.images.items[i] = NULL;
		ri.Z_Free( img );
		n++;
	}
	s_imagesTotal = tr.images.count;
	return n;
}

static void R_ReleaseEmptyChunks( void ) {
	int i;

	for ( i = 0; i < vk_world.num_image_chunks; i++ ) {
		ImageChunk_t *chunk = &vk_world.image_chunks[i];

		if ( chunk->memory != VK_NULL_HANDLE && chunk->items == 0 ) {
			VK_FREE_MEMORY( vk.device, chunk->memory );
			chunk->memory = VK_NULL_HANDLE;
			chunk->size = chunk->used = 0;
			s_chunkFree[i].clear();
		}
	}
	while ( vk_world.num_image_chunks > 0 && vk_world.image_chunks[vk_world.num_image_chunks - 1].memory == VK_NULL_HANDLE ) {
		vk_world.num_image_chunks--;
	}
}

/*
the map has loaded: what it did not use goes, the way the OpenGL renderer does it, but only once its first frames
have run, since cgame asks for player models right after the load ends
*/
#define SWEEP_GRACE_MSEC	1500
#define SWEEP_GRACE_FRAMES	10

static int s_sweepDue;	// 0 = no sweep pending
static int s_sweepFrames;

static void R_SweepUnusedKept( void ) {
	uint64_t bytes = 0;
	size_t i, pending;

	s_sweepDue = 0;
	R_FreeUnusedKeptImages( &bytes );
	pending = s_pendingFree.size();
	if ( pending ) {
		vk_wait_idle();
		for ( i = 0; i < pending; i++ ) {
			R_ChunkRangeFree( s_pendingFree[i] );
		}
		s_pendingFree.clear();
	}
	R_ReleaseEmptyChunks();
}

void R_ImagesLevelLoadEnd( void ) {
	if ( !tr.images.items ) {
		return;
	}
	s_sweepDue = ri.Milliseconds() + SWEEP_GRACE_MSEC;
	if ( !s_sweepDue ) {
		s_sweepDue = 1;
	}
	s_sweepFrames = 0;
}

// called as a frame begins, before anything is recorded
void R_ImagesFrameSweep( void ) {
	if ( s_sweepDue && ++s_sweepFrames >= SWEEP_GRACE_FRAMES && ri.Milliseconds() - s_sweepDue >= 0 && tr.images.items ) {
		R_SweepUnusedKept();
	}
}

static void allocate_and_bind_image_memory( image_t *image ) {
	VkMemoryRequirements memory_requirements;
	VkDeviceSize		alignment, size;
	ImageChunk_t		*chunk;
	memRange_t			r;
	uint32_t			memoryType;

	qvkGetImageMemoryRequirements(vk.device, image->handle, &memory_requirements);

	// allow up to double the chunk size, if required
	if ( memory_requirements.size > (vk.image_chunk_size * 2) ) {
		Com_Error(ERR_DROP, "Vulkan: could not allocate memory, image is too large (%ikbytes).",
			(int)(memory_requirements.size / 1024));
	}

	alignment = memory_requirements.alignment;
	memoryType = vk_find_memory_type(memory_requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	if ( !R_ChunkRangeAlloc( memory_requirements.size, alignment, &r ) ) {
		VkMemoryAllocateInfo alloc_info;
		VkDeviceMemory memory;
		VkResult result;
		uint64_t freed = 0;
		int slot;

		// default size is sufficient or create larger chunk
		if ( memory_requirements.size <= vk.image_chunk_size )
			size = vk.image_chunk_size;
		else {
			size = (vk.image_chunk_size * 2);

			ri.Printf(PRINT_DEVELOPER, "Vulkan: create new large memory chunk for image with size (%ikbytes)\n",
				(int)(memory_requirements.size / 1024));
		}

		// rather than grow past the budget, give up kept images this load has not asked for
		if ( tr.images.count < s_imagesTotal && R_ChunkOverBudget( size, memoryType ) ) {
			R_FreeUnusedKeptImages( &freed );
			R_ReleaseEmptyChunks();
			if ( R_ChunkRangeAlloc( memory_requirements.size, alignment, &r ) ) {
				goto bind;
			}
		}

		alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		alloc_info.pNext = NULL;
		alloc_info.allocationSize = size;
		alloc_info.memoryTypeIndex = memoryType;

		result = VK_ALLOCATE_MEMORY(vk.device, &alloc_info, &memory, "imag memory" );

		// out of memory: give up the unused kept images and try again
		if ( result < 0 && tr.images.count < s_imagesTotal ) {
			R_FreeUnusedKeptImages( &freed );
			R_ReleaseEmptyChunks();
			if ( R_ChunkRangeAlloc( memory_requirements.size, alignment, &r ) ) {
				goto bind;
			}
			result = VK_ALLOCATE_MEMORY(vk.device, &alloc_info, &memory, "imag memory" );
		}

		if (result < 0) {
			ri.Error(ERR_DROP, "%s", va("GPU memory heap overflow: Code %i", result));
			vk_restart_swapchain( __func__ );
		}

		for ( slot = 0; slot < vk_world.num_image_chunks; slot++ ) {
			if ( vk_world.image_chunks[slot].memory == VK_NULL_HANDLE ) {
				break;
			}
		}
		if ( slot == vk_world.num_image_chunks ) {
			if (vk_world.num_image_chunks >= MAX_IMAGE_CHUNKS) {
				VK_FREE_MEMORY( vk.device, memory );
				Com_Error(ERR_DROP, "Image chunk limit has been reached");
			}
			vk_world.num_image_chunks++;
		}

		chunk = &vk_world.image_chunks[slot];
		chunk->memory = memory;
		chunk->used = memory_requirements.size;
		chunk->size = size;
		chunk->items = 1;
		s_chunkFree[slot].clear();

		VK_SET_OBJECT_NAME(memory, va("image memory chunk %i", slot), VK_DEBUG_REPORT_OBJECT_TYPE_DEVICE_MEMORY_EXT);

		r.chunk = slot;
		r.offset = 0;
		r.size = (uint32_t)memory_requirements.size;
	}

bind:
	image->memChunk = r.chunk;
	image->memOffset = r.offset;
	image->memSize = r.size;
	VK_CHECK(qvkBindImageMemory(vk.device, image->handle, vk_world.image_chunks[r.chunk].memory, r.offset));
}

void vk_update_descriptor_set( image_t *image, qboolean mipmap ) {
	Vk_Sampler_Def sampler_def;
	VkDescriptorImageInfo image_info;
	VkWriteDescriptorSet descriptor_write;

	Com_Memset(&sampler_def, 0, sizeof(sampler_def));

	sampler_def.address_mode = image->wrapClampMode;

	if (mipmap && (image->flags & IMGFLAG_2DMIPS)) {
		sampler_def.gl_mag_filter = GL_LINEAR;
		sampler_def.gl_min_filter = GL_LINEAR_MIPMAP_LINEAR;
		sampler_def.noAnisotropy = qtrue;
		sampler_def.lodBias = MIPS2D_LOD_BIAS;
	}
	else if (mipmap) {
		sampler_def.gl_mag_filter = gl_filter_max;
		sampler_def.gl_min_filter = gl_filter_min;
		sampler_def.lowEnd = r_potato->integer ? qtrue : qfalse;
	}
	else {
		sampler_def.gl_mag_filter = GL_LINEAR;
		sampler_def.gl_min_filter = GL_LINEAR;
		// no anisotropy without mipmaps
		sampler_def.noAnisotropy = qtrue;
	}

	image_info.sampler = vk_find_sampler(&sampler_def);
	image_info.imageView = image->view;
	image_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	descriptor_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	descriptor_write.dstSet = image->descriptor_set;
	descriptor_write.dstBinding = 0;
	descriptor_write.dstArrayElement = 0;
	descriptor_write.descriptorCount = 1;
	descriptor_write.pNext = NULL;
	descriptor_write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	descriptor_write.pImageInfo = &image_info;
	descriptor_write.pBufferInfo = NULL;
	descriptor_write.pTexelBufferView = NULL;

	qvkUpdateDescriptorSets(vk.device, 1, &descriptor_write, 0, NULL);
}

void vk_create_image( image_t *image, int width, int height, int mip_levels ) {
	VkFormat format = (VkFormat)image->internalFormat;

	if ( image->handle ) {
		qvkDestroyImage( vk.device, image->handle, NULL );
		image->handle = VK_NULL_HANDLE;
	}
	if ( image->memSize ) {
		const memRange_t r = { image->memChunk, image->memOffset, image->memSize };
		s_pendingFree.push_back( r );
		image->memSize = 0;
	}

	if ( image->view ) {
		qvkDestroyImageView( vk.device, image->view, NULL );
		image->view = VK_NULL_HANDLE;
	}
	// create image
	{
		VkImageCreateInfo desc;
		desc.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		desc.pNext = NULL;
		desc.flags = 0;
		desc.imageType = VK_IMAGE_TYPE_2D;
		desc.format = format;
		desc.extent.width = width;
		desc.extent.height = height;
		desc.extent.depth = 1;
		desc.mipLevels = mip_levels;
		desc.arrayLayers = 1;
		desc.samples = VK_SAMPLE_COUNT_1_BIT;
		desc.tiling = VK_IMAGE_TILING_OPTIMAL;
		desc.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		desc.queueFamilyIndexCount = 0;
		desc.pQueueFamilyIndices = NULL;
		desc.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		VK_CHECK( qvkCreateImage( vk.device, &desc, NULL, &image->handle ) );

		allocate_and_bind_image_memory( image );
	}

	// create image view
	{
		VkImageViewCreateInfo desc;
		desc.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		desc.pNext = NULL;
		desc.flags = 0;
		desc.image = image->handle;
		desc.viewType = VK_IMAGE_VIEW_TYPE_2D;
		desc.format = format;
		desc.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
		desc.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
		desc.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
		desc.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
		desc.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		desc.subresourceRange.baseMipLevel = 0;
		desc.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
		desc.subresourceRange.baseArrayLayer = 0;
		desc.subresourceRange.layerCount = 1;
		VK_CHECK( qvkCreateImageView( vk.device, &desc, NULL, &image->view ) );
	}

	if ( !vk.active ) // splash screen does not require a descriptorset
		return;

	// create associated descriptor set
	if ( image->descriptor_set == VK_NULL_HANDLE )
	{
		vk_alloc_image_descriptor( image );
	}

	vk_update_descriptor_set( image, mip_levels > 1 ? qtrue : qfalse );

	VK_SET_OBJECT_NAME( image->handle, image->imgName, VK_DEBUG_REPORT_OBJECT_TYPE_IMAGE_EXT );
	VK_SET_OBJECT_NAME( image->view, image->imgName, VK_DEBUG_REPORT_OBJECT_TYPE_IMAGE_VIEW_EXT );
	VK_SET_OBJECT_NAME( image->descriptor_set, image->imgName, VK_DEBUG_REPORT_OBJECT_TYPE_DESCRIPTOR_SET_EXT );
}

static void vk_destroy_image_resources( VkImage *image, VkImageView *imageView )
{
	vk_flush_upload_batch();

	if ( image != NULL ) {
		if ( *image != VK_NULL_HANDLE ) {
			qvkDestroyImage( vk.device, *image, NULL );
			*image = VK_NULL_HANDLE;
		}
	}
	if ( imageView != NULL ) {
		if ( *imageView != VK_NULL_HANDLE ) {
			qvkDestroyImageView( vk.device, *imageView, NULL );
			*imageView = VK_NULL_HANDLE;
		}
	}
}


void vk_delete_textures( void ) {
	uint32_t i;

	s_sweepDue = 0;
	vk_wait_idle();

	if ( s_kept.items ) {
		R_InitImagesPool();
	}

	if ( s_imagesTotal == 0 ) {
		return;
	}

	for (i = 0; i < s_imagesTotal; i++) {
		image_t *img = tr.images.items[i];
		vk_destroy_image_resources( &img->handle, &img->view );

		// img->descriptor will be released with pool reset
	}

	R_DestroyImagesPool();
	Com_Memset( hashTable, 0, sizeof( hashTable ) );

	Com_Memset(tr.scratchImage, 0, sizeof(tr.scratchImage));
	Com_Memset(glState.currenttextures, 0, sizeof(glState.currenttextures));
}

// what a texture's pixels depend on besides its file and flags
static unsigned int R_KeptImagesKey( void ) {
	const int values[] = {
		r_picmip->integer, r_roundImagesDown->integer, r_texturebits->integer, r_colorMipLevels->integer, r_simpleMipMaps->integer,
		r_smartpicmip ? r_smartpicmip->integer : 0, r_mapOverBrightBits->integer, (int)vk.compressed_format, glConfig.maxTextureSize,
		(int)glConfig.deviceSupportsGamma, (int)vk.fboActive, tr.overbrightBits, tr.identityLightByte
	};
	unsigned int h = 2166136261u;
	size_t i;

	for ( i = 0; i < sizeof( values ); i++ )
		h = ( h ^ ( (const byte *)values )[i] ) * 16777619u;
	for ( i = 0; i < 256; i++ )
		h = ( h ^ s_intensitytable[i] ) * 16777619u;
	for ( i = 0; i < 256; i++ )
		h = ( h ^ s_gammatable[i] ) * 16777619u;
	return h;
}

// with these an image depends on when in the load it was first asked for
static qboolean R_KeptImagesAllowed( void ) {
	return (qboolean)( r_nomip->integer == 0 && r_mapGreyScale->value == 0.0f );
}

/*
the map-change shutdown: the images stay, unused, for the next R_Init
*/
qboolean vk_keep_textures( void ) {
	uint32_t i;

	if ( !vk.active || !R_KeptImagesAllowed() ) {
		return qfalse;
	}
	if ( s_kept.items && !tr.images.items ) {
		return qtrue;	// a second shutdown without an init between
	}
	if ( !tr.images.items || s_kept.items ) {
		return qfalse;
	}
	if ( s_sweepDue ) {
		R_SweepUnusedKept();
	}

	vk_wait_idle();

	for ( i = 0; i < s_imagesTotal; i++ ) {
		tr.images.items[i]->descriptor_set = VK_NULL_HANDLE;	// the pool is reset
	}

	s_kept.items = tr.images.items;
	s_kept.total = s_imagesTotal;
	s_kept.capacity = tr.images.capacity;

	tr.images.items = NULL;
	tr.images.count = 0;
	tr.images.capacity = 0;
	s_imagesTotal = 0;

	Com_Memset(tr.scratchImage, 0, sizeof(tr.scratchImage));
	Com_Memset(glState.currenttextures, 0, sizeof(glState.currenttextures));
	return qtrue;
}

// past this many chunks everything kept goes; memory is otherwise held in check by R_ImagesLevelLoadEnd and the budget
static qboolean R_KeptImagesOverBudget( void ) {
	return (qboolean)( vk_world.num_image_chunks > MAX_IMAGE_CHUNKS / 2 );
}

// a file in a folder now wins over the pk3 a kept image was read from
static qboolean R_KeptImageHasLooseFile( const char *name ) {
	static const char *extensions[] = { "jpg", "png", "tga" };
	char stripped[MAX_QPATH];
	size_t i;

	if ( ri.FS_LooseFileExists( name ) ) {
		return qtrue;
	}
	COM_StripExtension( name, stripped, sizeof( stripped ) );
	for ( i = 0; i < ARRAY_LEN( extensions ); i++ ) {
		if ( ri.FS_LooseFileExists( va( "%s.%s", stripped, extensions[i] ) ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static image_t *R_FindKeptImage( const char *name ) {
	image_t *image;

	if ( tr.images.count == s_imagesTotal ) {
		return NULL;
	}
	for ( image = hashTable[generateHashValue( name )]; image; image = image->next ) {
		if ( image->loadGen != s_imageLoadGen && !Q_stricmp( name, image->imgName ) ) {
			return image;
		}
	}
	return NULL;
}

// everything R_CreateImage does to a new image, also for a kept one that is built again
// the flags an image ends up with: a name can change what was asked
static imgFlags_t R_EffectiveImageFlags( const char *name, int namelen, imgFlags_t flags ) {
	int out = flags;

    if (namelen > 6 && Q_stristr(name, "maps/") == name && Q_stristr(name + 6, "/lm_") != NULL) {
        // external lightmap atlases stored in maps/<mapname>/lm_XXXX textures
        //image->flags = IMGFLAG_NOLIGHTSCALE | IMGFLAG_NO_COMPRESSION | IMGFLAG_NOSCALE | IMGFLAG_COLORSHIFT;
		out |= IMGFLAG_NO_COMPRESSION | IMGFLAG_NOSCALE;
    }
	if (r_smartpicmip && r_smartpicmip->integer && Q_stricmpn(name, "textures/", 9)) {
		out &= ~(IMGFLAG_PICMIP);
	}
	return (imgFlags_t)out;
}

struct workerScratch_t {
	imageScratch_t s;
	workerScratch_t() {
		memset( &s, 0, sizeof( s ) );
		s.upload.worker = s.resample.worker = s.mip.worker = s.compress.worker = s.convert.worker = qtrue;
	}
	~workerScratch_t() {
		free( s.upload.buffer ); free( s.resample.buffer ); free( s.mip.buffer ); free( s.compress.buffer ); free( s.convert.buffer );
	}
};

// main thread, when a predecode job is made: can its upload data be built ahead, and from what
static qboolean R_PrepareUploadArg( const char *name, int arg, predecodePrep_t *in ) {
	// r_nomip and r_mapGreyScale make the result depend on when in a load the image is asked for
	if ( r_nomip->integer || r_mapGreyScale->value > 0 || !r_simpleMipMaps->integer
		|| ( r_texturebits->integer && r_texturebits->integer <= 16 ) ) {
		return qfalse;
	}
	in->v[0] = arg;
	in->v[1] = (int)R_KeptImagesKey();
	return qtrue;
}

// predecode thread
static void *R_PrepareUpload( const char *file, const byte *pic, int width, int height, const predecodePrep_t *in ) {
	static thread_local workerScratch_t scratch;

	if ( ( width & ( width - 1 ) ) || ( height & ( height - 1 ) ) || width > 2048 || height > 2048 ) {
		return NULL;
	}
	const imgFlags_t flags = R_EffectiveImageFlags( file, (int)strlen( file ) + 1, (imgFlags_t)in->v[0] );
	if ( vk.compressed_format && !( flags & IMGFLAG_NO_COMPRESSION ) ) {
		return NULL;
	}
	Image_Upload_Data up;
	int format = 0;
	vk_generate_upload( flags, width, height, &format, qfalse, &scratch.s, (byte *)pic, &up );

	imagePrepared_t *out = (imagePrepared_t *)malloc( sizeof( *out ) + up.buffer_size );
	if ( !out ) {
		return NULL;
	}
	out->flags = flags;
	out->width = width;
	out->height = height;
	out->key = (unsigned)in->v[1];
	out->format = format;
	out->baseWidth = up.base_level_width;
	out->baseHeight = up.base_level_height;
	out->mips = up.mip_levels;
	out->size = up.buffer_size;
	memcpy( out + 1, up.buffer, up.buffer_size );
	return out;
}

static imagePrepared_t *R_TakePreparedUpload( image_t *image, byte *pic ) {
	if ( !pic || pic != s_preparedPic ) {
		return NULL;
	}
	s_preparedPic = NULL;
	imagePrepared_t *p = (imagePrepared_t *)R_PredecodeTakePrepared( pic );
	if ( !p ) {
		return NULL;
	}
	if ( p->flags != (int)image->flags || p->width != image->width || p->height != image->height || p->key != R_KeptImagesKey() ) {
		free( p );
		return NULL;
	}
	return p;
}

static void R_SetupImage( image_t *image, byte *pic, int width, int height, imgFlags_t flags, int namelen ) {
	image->loadGen = s_imageLoadGen;
	image->reqFlags = flags;
	image->noCarry = qfalse;

    image->flags = R_EffectiveImageFlags( image->imgName, namelen, flags );
    image->width = width;
    image->height = height;

    if (flags & IMGFLAG_CLAMPTOBORDER)
        image->wrapClampMode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    else if (flags & IMGFLAG_CLAMPTOEDGE)
        image->wrapClampMode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    else
        image->wrapClampMode = VK_SAMPLER_ADDRESS_MODE_REPEAT;

    vk_upload_image( image, pic );
	
#if 0
	const char *psNewName = GenerateImageMappingName(name);
	//Q_strncpyz(image->imgName, psNewName, sizeof(image->imgName));
	R_Add_AllocatedImage(image);
#endif 

}


image_t *R_CreateImage( const char *name, byte *pic, int width, int height, imgFlags_t flags ){
    image_t				*image;
    int					namelen;
    long				hash;

    namelen = (int)strlen(name) + 1;
    if (namelen > MAX_QPATH) {
        ri.Error(ERR_DROP, "R_CreateImage: \"%s\" is too long", name);
    }

#if 0
	image = noLoadImage(name, flags);
	if (image) {
		return image;
	}
#endif

    //image = (image_t*)Z_Malloc(sizeof(*image) + namelen + namelen2, TAG_IMAGE_T, qtrue);
    //image = (image_t*)ri.Hunk_Alloc(sizeof(*image) + namelen, h_low);
	image = R_FindKeptImage( name );
	if ( image ) {
		R_UseKeptImage( image );
	} else {
		image = (image_t*)Z_Malloc(sizeof(*image) + namelen, TAG_IMAGE_T);
		Com_Memset(image, 0, sizeof(*image) + namelen);

		image->imgName = (char*)(image + 1);
		strcpy(image->imgName, name);

		hash = generateHashValue(name);
		image->next = hashTable[hash];
		hashTable[hash] = image;

		R_AddImageToPool(image);
	}

	R_SetupImage( image, pic, width, height, flags, namelen );
    return image;
}

image_t *R_FindImageFile( const char *name, imgFlags_t flags ){
        image_t		*image;
        int			width, height;
        byte		*pic;
        int			hash;

		if (!name || ri.Cvar_VariableIntegerValue("dedicated"))	// stop ghoul2 horribleness as regards image loading from server
		{
			return NULL;
		}
		R_PredecodeNote( name, (int)flags );

        hash = generateHashValue(name);

        //
        // see if the image is already loaded
#if 0
		image = noLoadImage(name, flags);
		if (image) {
			return image;
		}
#endif
        image_t *rebuild = NULL;
        for (image = hashTable[hash]; image; image = image->next) {
            if (!Q_stricmp(name, image->imgName)) {
                if ( image->loadGen != s_imageLoadGen ) {
                    // kept from an earlier load
                    if ( image->noCarry || image->reqFlags != flags || image->view == VK_NULL_HANDLE
                        || ri.FS_SearchIdentity() != s_keptSearchIdentity || R_KeptImageHasLooseFile( name ) ) {
                        rebuild = image;
                        break;
                    }
                    R_UseKeptImage( image );
                    return image;
                }
                // the white image can be used with any set of parms, but other mismatches are errors
                if (strcmp(name, "*white")) {
                    if (image->flags != flags) {
                        ri.Printf(PRINT_DEVELOPER, "WARNING: reused image %s with mixed flags (%i vs %i)\n", name, image->flags, flags);
                    }
                }
                return image;
            }
        }

        //
        // load the pic from disk
        //
        const int looseReads = ri.FS_LooseReadCount();
        R_LoadImage(name, &pic, &width, &height);
        if (pic == NULL) {
            return NULL;
        }

		// refuse to find any files not power of 2 dims...
		//
		if ((width & (width - 1)) || (height & (height - 1)))
		{
			ri.Printf(PRINT_ALL, "Refusing to load non-power-2-dims(%d,%d) pic \"%s\"...\n", width, height, name);
			return NULL;
		}

        if (tr.mapLoading && r_mapGreyScale->value > 0) {
            byte *img;
            int i;
            for (i = 0, img = pic; i < width * height; i++, img += 4) {
                if (r_mapGreyScale->integer) {
                    byte luma = LUMA(img[0], img[1], img[2]);
                    img[0] = luma;
                    img[1] = luma;
                    img[2] = luma;
                }
                else {
                    float luma = LUMA(img[0], img[1], img[2]);
                    img[0] = LERP(img[0], luma, r_mapGreyScale->value);
                    img[1] = LERP(img[1], luma, r_mapGreyScale->value);
                    img[2] = LERP(img[2], luma, r_mapGreyScale->value);
                }
            }
		}

        s_preparedPic = ( tr.mapLoading && r_mapGreyScale->value > 0 ) ? NULL : pic;
        if ( rebuild ) {
            image = rebuild;
            R_UseKeptImage( image );
            R_SetupImage( image, pic, width, height, flags, (int)strlen( name ) + 1 );
        } else {
            image = R_CreateImage(name, pic, width, height, flags);
        }
        s_preparedPic = NULL;
        // a loose file, or a lookup under a pak list that changed since this load began
        if ( ri.FS_LooseReadCount() != looseReads || ri.FS_SearchIdentity() != s_keptSearchIdentity ) {
            image->noCarry = qtrue;
        }
        ri.Z_Free(pic);
        return image;
}

// hint for an image a lookup would have to read
void R_PredecodeImage( const char *name )
{
	if ( !name || !name[0] || name[0] == '*' || name[0] == '$' ) {
		return;
	}
	for ( image_t *image = hashTable[generateHashValue( name )]; image; image = image->next ) {
		if ( !Q_stricmp( name, image->imgName ) ) {
			if ( image->loadGen == s_imageLoadGen || ( !image->noCarry && image->view != VK_NULL_HANDLE ) ) {
				return;
			}
			break;
		}
	}
	R_PredecodeHint( name );
}

// NULL ends and saves the list, "" drops it
void RE_ImageHints( const char *list )
{
	if ( list && list[0] ) {
		R_PredecodeListBegin( list, R_PredecodeImage );
	} else {
		R_PredecodeListEnd( (qboolean)!list );
	}
}

void RE_UploadCinematic( int cols, int rows, const byte *data, int client, qboolean dirty )
{
	image_t *image;

    if ( !tr.scratchImage[client] ) {
		tr.scratchImage[client] = R_CreateImage(va("*scratch%i", client), (byte*)data, cols, rows, 
			IMGFLAG_CLAMPTOEDGE | IMGFLAG_RGB | IMGFLAG_NOSCALE | IMGFLAG_NO_COMPRESSION);
		return;
    }

    image = tr.scratchImage[client];

    vk_bind( image );

    // if the scratchImage isn't in the format we want, specify it as a new texture
    if ( cols != image->width || rows != image->height )  {
		image->width = image->uploadWidth = cols;
		image->height = image->uploadHeight = rows;

		vk_create_image( image, cols, rows, 1 );
		vk_upload_image_data( image, 0, 0, cols, rows, 1, (byte*)data, cols * rows * 4, qfalse );

    }
    else if (dirty)
    {
        vk_upload_image_data( image, 0, 0, cols, rows, 1, (byte*)data, cols * rows * 4, qtrue );
    }
}

static int Hex( char c )
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'A' && c <= 'F') {
		return 10 + c - 'A';
	}
	if (c >= 'a' && c <= 'f') {
		return 10 + c - 'a';
	}

	return -1;
}

/*
==================
R_BuildDefaultImage

Create solid color texture from following input formats (hex):
#rgb
#rrggbb
==================
*/
static qboolean R_BuildDefaultImage( const char *format ) {
	byte data[DEFAULT_SIZE][DEFAULT_SIZE][4];
	byte color[4];
	int i, len, hex[6];
	int x, y;

	if (*format++ != '#') {
		return qfalse;
	}

	len = (int)strlen(format);
	if (len <= 0 || len > 6) {
		return qfalse;
	}

	for (i = 0; i < len; i++) {
		hex[i] = Hex(format[i]);
		if (hex[i] == -1) {
			return qfalse;
		}
	}

	switch (len) {
	case 3: // #rgb
		color[0] = hex[0] << 4 | hex[0];
		color[1] = hex[1] << 4 | hex[1];
		color[2] = hex[2] << 4 | hex[2];
		color[3] = 255;
		break;
	case 6: // #rrggbb
		color[0] = hex[0] << 4 | hex[1];
		color[1] = hex[2] << 4 | hex[3];
		color[2] = hex[4] << 4 | hex[5];
		color[3] = 255;
		break;
	default: // unsupported format
		return qfalse;
	}

	for (y = 0; y < DEFAULT_SIZE; y++) {
		for (x = 0; x < DEFAULT_SIZE; x++) {
			data[x][y][0] = color[0];
			data[x][y][1] = color[1];
			data[x][y][2] = color[2];
			data[x][y][3] = color[3];
		}
	}

	tr.defaultImage = R_CreateImage("*default", (byte *)data, DEFAULT_SIZE, DEFAULT_SIZE, IMGFLAG_MIPMAP);

	return qtrue;
}

static void R_CreateDefaultImage( void )
{
	uint32_t x;
	byte data[DEFAULT_SIZE][DEFAULT_SIZE][4];

	vk_debug("%s \n", __func__);

	if (r_defaultImage->string[0])
	{
		// build from format
		if (R_BuildDefaultImage(r_defaultImage->string))
			return;

		// load from external file
		tr.defaultImage = R_FindImageFile(r_defaultImage->string, IMGFLAG_MIPMAP | IMGFLAG_PICMIP);
		if (tr.defaultImage)
			return;
	}

	// the default image will be a box, to allow you to see the mapping coordinates
	Com_Memset(data, 32, sizeof(data));

	for (x = 0; x < DEFAULT_SIZE; x++)
	{
		data[0][x][0] =
		data[0][x][1] =
		data[0][x][2] =
		data[0][x][3] = 255;

		data[x][0][0] =
		data[x][0][1] =
		data[x][0][2] =
		data[x][0][3] = 255;

		data[DEFAULT_SIZE - 1][x][0] =
		data[DEFAULT_SIZE - 1][x][1] =
		data[DEFAULT_SIZE - 1][x][2] =
		data[DEFAULT_SIZE - 1][x][3] = 255;

		data[x][DEFAULT_SIZE - 1][0] =
		data[x][DEFAULT_SIZE - 1][1] =
		data[x][DEFAULT_SIZE - 1][2] =
		data[x][DEFAULT_SIZE - 1][3] = 255;
	}

	tr.defaultImage = R_CreateImage("*default", (byte*)data, DEFAULT_SIZE, DEFAULT_SIZE, IMGFLAG_MIPMAP);
}

static void R_CreateDlightImage( void )
{
    int		width, height;
    byte	*pic;

	vk_debug("%s \n", __func__);

    R_LoadImage("gfx/2d/dlight", &pic, &width, &height);
    if (pic)
    {
        tr.dlightImage = R_CreateImage("*dlight", pic, width, height, IMGFLAG_CLAMPTOEDGE);
        Z_Free(pic);
    }
    else
    {	// if we dont get a successful load
        int		x, y;
        byte	data[DLIGHT_SIZE][DLIGHT_SIZE][4];
        int		b;

        // make a centered inverse-square falloff blob for dynamic lighting
        for (x = 0; x < DLIGHT_SIZE; x++) {
            for (y = 0; y < DLIGHT_SIZE; y++) {
                float	d;

                d = (DLIGHT_SIZE / 2 - 0.5f - x) * (DLIGHT_SIZE / 2 - 0.5f - x) +
                    (DLIGHT_SIZE / 2 - 0.5f - y) * (DLIGHT_SIZE / 2 - 0.5f - y);
                b = 4000 / d;
                if (b > 255) {
                    b = 255;
                }
                else if (b < 75) {
                    b = 0;
                }
                data[y][x][0] =
                    data[y][x][1] =
                    data[y][x][2] = b;
                data[y][x][3] = 255;
            }
        }
        tr.dlightImage = R_CreateImage("*dlight", (byte*)data, DLIGHT_SIZE, DLIGHT_SIZE, IMGFLAG_CLAMPTOEDGE);
    }
}

static void R_CreateFogImage( void )
{
    int		x, y;
    byte	*data;
    float	d;

	vk_debug("%s \n", __func__);

    data = (unsigned char*)Hunk_AllocateTempMemory(FOG_S * FOG_T * 4);

    // S is distance, T is depth
    for (x = 0; x < FOG_S; x++) {
        for (y = 0; y < FOG_T; y++) {
            d = R_FogFactor((x + 0.5f) / FOG_S, (y + 0.5f) / FOG_T);

            data[(y * FOG_S + x) * 4 + 0] =
            data[(y * FOG_S + x) * 4 + 1] =
            data[(y * FOG_S + x) * 4 + 2] = 255;
            data[(y * FOG_S + x) * 4 + 3] = 255 * d;
        }
    }

    tr.fogImage = R_CreateImage("*fog", data, FOG_S, FOG_T, IMGFLAG_CLAMPTOEDGE);
    ri.Hunk_FreeTempMemory(data);
}

/*
==================
R_CreateBuiltinImages
==================
*/
static void R_CreateBuiltinImages( void ) {
	int		x, y;
	byte	data[DEFAULT_SIZE][DEFAULT_SIZE][4];

	vk_debug("%s \n", __func__);

	R_CreateDefaultImage();

	// we use a solid white image instead of disabling texturing
	Com_Memset(data, 255, sizeof(data));
	tr.whiteImage = R_CreateImage("*white", (byte*)data, 8, 8, IMGFLAG_NONE);

	Com_Memset(data, 0, sizeof(data));
	tr.blackImage = R_CreateImage("*black", (byte*)data, 8, 8, IMGFLAG_NONE);

	// with overbright bits active, we need an image which is some fraction of full color,
	// for default lightmaps, etc
	for ( x = 0; x < DEFAULT_SIZE; x++ ) {
		for ( y = 0; y < DEFAULT_SIZE; y++ ) {
			data[y][x][0] =
			data[y][x][1] =
			data[y][x][2] = tr.identityLightByte;
			data[y][x][3] = 255;
		}
	}
	tr.identityLightImage = R_CreateImage("*identityLight", (byte*)data, 8, 8, IMGFLAG_NONE);

	//for ( x = 0; x < ARRAY_LEN( tr.scratchImage ); x++ ) {
		// scratchimage is usually used for cinematic drawing
		//tr.scratchImage[x] = R_CreateImage( "*scratch", (byte*)data, DEFAULT_SIZE, DEFAULT_SIZE,
		//	IMGFLAG_PICMIP | IMGFLAG_CLAMPTOEDGE | IMGFLAG_RGB );
	//}

	R_CreateDlightImage();
	R_CreateFogImage();
}

void R_InitImages( void )
{
	vk_debug("Initialize images \n");

	// initialize linear gamma table before setting color mappings for the first time
	int i;
	for ( i = 0; i < 256; i++ )
		s_gammatable_linear[i] = (unsigned char)i;

    // build brightness translation tables
    R_SetColorMappings();

	R_PredecodeSetPrepare( R_PrepareUploadArg, R_PrepareUpload );

	s_imageLoadGen++;
	const unsigned int key = R_KeptImagesKey();
	const int searchIdentity = ri.FS_SearchIdentity();

	if ( s_imagesTotal && ( key != s_keptKey || searchIdentity != s_keptSearchIdentity || !R_KeptImagesAllowed() || R_KeptImagesOverBudget() ) ) {
		vk_delete_textures();
		vk_free_image_chunks();
		R_InitImagesPool();
	}
	if ( !s_imagesTotal ) {
		Com_Memset(hashTable, 0, sizeof(hashTable));
	}
	s_keptKey = key;
	s_keptSearchIdentity = searchIdentity;

	// create default texture and white texture
	R_CreateBuiltinImages();

	vk_update_post_process_pipelines();
}