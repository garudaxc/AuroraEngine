#ifndef GATEXTURE_H
#define GATEXTURE_H

#include "Core/Types.h"
#include "Resource/ResourceManager.h"
#include <memory>
namespace Aurora
{

struct Surface
{
	enum Format
	{
		FMT_A32B32G32R32F = 0,
		FMT_A16B16G16R16F,
		FMT_A16B16G16R16,
		FMT_R8G8B8A8,
		FMT_R32F,
		FMT_R32_TYPELESS,
		FMT_R16F,
		FMT_D24S8,
		FMT_D16,
		FMT_NULL,
		FMT_INTZ,
		FMT_R8G8B8A8_SRGB,
		FMT_D32F,
		FMT_R16G16F,
		FMT_ASTC_4x4_UNORM,
		FMT_ASTC_4x4_SRGB,
		FMT_ASTC_6x6_UNORM,
		FMT_ASTC_6x6_SRGB,
		FMT_BC7_UNORM,
		FMT_BC7_SRGB,
		FMT_BC1_UNORM,
		FMT_BC1_SRGB,
		FMT_BC4_UNORM,
		FMT_BC5_UNORM,
		FMT_R16_UNORM,
		FMT_R8_UNORM,
	};

	enum Usage
	{
		USAGE_DEFAULT		= 0,
		USAGE_RENDERTARGET,
		USAGE_DEPTHSTENCIL,
	};

	static uint GetStride(Format fmt);

	static uint GetNumElement(Format fmt);

	static bool IsCompressed(Format fmt);

	static uint GetBlockExtent(Format fmt);

	static uint GetBlockBytes(Format fmt);

	static size_t ComputeMipSize(Format fmt, uint width, uint height);

	static size_t ComputeMipChainSize(Format fmt, uint width, uint height, uint mipLevels, uint layers = 1);
};


inline constexpr const char* SurfaceUsageName[] = 
{
	"USAGE_DEFAULT",
	"USAGE_RENDERTARGET",
	"USAGE_DEPTHSTENCIL",
};



class Texture : public Resource
{
public:
	enum Type
	{
		TP_2D,
		TP_3D,
		TP_CUBE,
		TP_2D_ARRAY,
	};

	struct Desc
	{
		uint	 nWidth;
		uint	 nHeight;
		uint	 nDepth;
		uint	 nMipLevels;

		Surface::Format nFormat;
		Surface::Usage nUsage;

		uint bDynamic : 1;
		uint bMultiSample : 1;
	};

	struct InitialData
	{
		const void* pixels = nullptr;
		size_t size = 0;
		uint rowPitch = 0;
	};


	Texture::Type		type_ = Texture::TP_2D;

	Texture(const Desc& desc);
	virtual ~Texture();

	virtual Type GetType() const { return type_;	 }

	const Desc& GetDesc() const		{	return m_Desc;	}

	virtual void Update(int /*nMip*/, const void* /*pData*/)	{}

	virtual uint GetFootprint() const	{	return 0;	}

protected:
	Desc m_Desc;

};





class RenderTarget : public Texture
{
public:
	enum DefinedSize
	{
		DS_FRAMEBUFFER_WIDTH = 0x1000000,
		DS_FRAMEBUFFER_HEIGHT,
		DS_FRAMEBUFFER_WIDTH_2_1,
		DS_FRAMEBUFFER_HEIGHT_2_1,
		DS_FRAMEBUFFER_WIDTH_4_1,
		DS_FRAMEBUFFER_HEIGHT_4_1,
		DS_FRAMEBUFFER_WIDTH_8_1,
		DS_FRAMEBUFFER_HEIGHT_8_1,
		DS_FRAMEBUFFER_WIDTH_16_1,
		DS_FRAMEBUFFER_HEIGHT_16_1,
	};


	RenderTarget(const Texture::Desc& desc);
	~RenderTarget();

	uint GetRealWidth() const;

	uint GetRealHeight() const;


	void*		HALHandleRT = nullptr;
};



class TextureManager
{
public:
	TextureManager();
	~TextureManager();

	void Initialize();
	void Finalize();
	static TextureManager*	Get();

	Texture*		GetTexture(const ResourceID& id);

private:
	Texture*		Find(const ResourceID& id);
	Texture*		Load(const ResourceID& id);

	map<ResourceID, std::unique_ptr<Texture>>	m_ResourcePool;
};

extern TextureManager GTextureManager;

}

#endif
