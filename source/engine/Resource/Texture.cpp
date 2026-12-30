#include "Core/stdheader.h"
#include "Resource/Texture.h"
#include "Render/RHI/Renderer.h"
#include "Core/Console.h"
#include "Core/Config.h"
#include "System/Util.h"
#include "Resource/FileSystem.h"

namespace Aurora
{

	struct FormatInfo
	{
		uint SizeInByte;

		uint NumElement;

		const char* Name;
	};

	//enum Format
	//{
	//	FMT_A32B32G32R32F,
	//	FMT_A16B16G16R16F,
	//	FMT_A16B16G16R16,
	//	FMT_R8G8B8A8,
	//	FMT_R32F,
	//	FMT_R32_TYPELESS,
	//	FMT_R16F,
	//	FMT_D24S8,
	//	FMT_D16,
	//	FMT_NULL,
	//	FMT_INTZ,
	//};

	static FormatInfo gSurfaceFormatInfo[] = 
	{
		{16, 4, "FMT_A32B32G32R32F"},
		{8, 4, "FMT_A16B16G16R16F"},
		{8, 4, "FMT_A16B16G16R16"},
		{4, 4, "FMT_R8G8B8A8"},
		{4, 1, "FMT_R32F"},
		{4, 1, "FMT_R32_TYPELESS"},
		{2, 1, "FMT_R16F"},
		{4, 2, "FMT_D24S8"},
		{2, 1, "FMT_D16"},
		{0, 1, "FMT_NULL"},
		{4, 1, "FMT_INTZ"},
		{4, 4, "FMT_R8G8B8A8_SRGB"},
		{4, 1, "FMT_D32F"},
		{4, 2, "FMT_R16G16F"},
		{16, 4, "FMT_ASTC_4x4_UNORM"},
		{16, 4, "FMT_ASTC_4x4_SRGB"},
		{16, 4, "FMT_ASTC_6x6_UNORM"},
		{16, 4, "FMT_ASTC_6x6_SRGB"},
		{16, 4, "FMT_BC7_UNORM"},
		{16, 4, "FMT_BC7_SRGB"},
		{8, 4, "FMT_BC1_UNORM"},
		{8, 4, "FMT_BC1_SRGB"},
		{8, 1, "FMT_BC4_UNORM"},
		{16, 2, "FMT_BC5_UNORM"},
		{2, 1, "FMT_R16_UNORM"},
		{1, 1, "FMT_R8_UNORM"},
	};


	uint Surface::GetStride(Format fmt)
	{
		return gSurfaceFormatInfo[fmt].SizeInByte;
	}

	uint Surface::GetNumElement(Format fmt)
	{
		return gSurfaceFormatInfo[fmt].NumElement;
	}

	bool Surface::IsCompressed(Format fmt)
	{
		switch (fmt)
		{
		case FMT_ASTC_4x4_UNORM:
		case FMT_ASTC_4x4_SRGB:
		case FMT_ASTC_6x6_UNORM:
		case FMT_ASTC_6x6_SRGB:
		case FMT_BC7_UNORM:
		case FMT_BC7_SRGB:
		case FMT_BC1_UNORM:
		case FMT_BC1_SRGB:
		case FMT_BC4_UNORM:
		case FMT_BC5_UNORM:
			return true;
		default:
			return false;
		}
	}

	uint Surface::GetBlockExtent(Format fmt)
	{
		switch (fmt)
		{
		case FMT_ASTC_4x4_UNORM:
		case FMT_ASTC_4x4_SRGB:
		case FMT_BC7_UNORM:
		case FMT_BC7_SRGB:
		case FMT_BC1_UNORM:
		case FMT_BC1_SRGB:
		case FMT_BC4_UNORM:
		case FMT_BC5_UNORM:
			return 4;
		case FMT_ASTC_6x6_UNORM:
		case FMT_ASTC_6x6_SRGB:
			return 6;
		default:
			return 1;
		}
	}

	uint Surface::GetBlockBytes(Format fmt)
	{
		switch (fmt)
		{
		case FMT_BC1_UNORM:
		case FMT_BC1_SRGB:
		case FMT_BC4_UNORM:
			return 8u;
		case FMT_BC5_UNORM:
		case FMT_BC7_UNORM:
		case FMT_BC7_SRGB:
		case FMT_ASTC_4x4_UNORM:
		case FMT_ASTC_4x4_SRGB:
		case FMT_ASTC_6x6_UNORM:
		case FMT_ASTC_6x6_SRGB:
			return 16u;
		default:
			return GetStride(fmt);
		}
	}

	size_t Surface::ComputeMipSize(Format fmt, uint width, uint height)
	{
		if (width == 0 || height == 0)
			return 0;
		const uint blockExtent = GetBlockExtent(fmt);
		const size_t blocksX = (static_cast<size_t>(width) + blockExtent - 1) / blockExtent;
		const size_t blocksY = (static_cast<size_t>(height) + blockExtent - 1) / blockExtent;
		return blocksX * blocksY * GetBlockBytes(fmt);
	}

	size_t Surface::ComputeMipChainSize(Format fmt, uint width, uint height, uint mipLevels, uint layers)
	{
		if (width == 0 || height == 0 || fmt == FMT_NULL)
			return 0;
		const uint actualMips = mipLevels == 0 ? 1u : mipLevels;
		const size_t actualLayers = layers == 0 ? 1u : static_cast<size_t>(layers);
		size_t total = 0;
		for (uint mip = 0; mip < actualMips; ++mip)
		{
			const uint mw = width >> mip ? (width >> mip) : 1u;
			const uint mh = height >> mip ? (height >> mip) : 1u;
			total += ComputeMipSize(fmt, mw, mh);
		}
		return total * actualLayers;
	}


extern IRenderDevice* GRenderDevice;


Texture::Texture(const Texture::Desc& desc):m_Desc(desc)
{
	HALHandle = nullptr;
}

Texture::~Texture()
{

}

//////////////////////////////////////////////////////////////////////////

RenderTarget::RenderTarget(const Texture::Desc& desc):
Texture(desc)
{

}

RenderTarget::~RenderTarget()
{
}

// convert pre-defined size to actual value
uint ConvertPredefinedSize(uint predefined)
{
	static float multiplier[] = {1.0f, 0.5f, 0.25f, 0.125f, 0.0625};

	uint size[2];
	GRenderDevice->GetFrameBufferSize(size[0], size[1]);
	
	uint idx = predefined & 0xff;

	return (uint)(multiplier[idx / 2] * size[idx % 2]);
}

uint RenderTarget::GetRealWidth() const
{
	if (m_Desc.nWidth & 0x1000000)
	{
		return ConvertPredefinedSize(m_Desc.nWidth);
	}
	else
	{
		return m_Desc.nWidth;
	}
}

uint RenderTarget::GetRealHeight() const
{
	if (m_Desc.nHeight & 0x1000000)
	{
		return ConvertPredefinedSize(m_Desc.nHeight);
	}
	else
	{
		return m_Desc.nHeight;
	}
	
}

//////////////////////////////////////////////////////////////////////////

TextureManager GTextureManager;
TextureManager::TextureManager()	{}
TextureManager::~TextureManager()	{}

void TextureManager::Initialize()
{
}

void TextureManager::Finalize()
{
	m_ResourcePool.clear();
}

Texture* TextureManager::GetTexture(const ResourceID& id)
{
	Texture* pTexture = Find(id);
	if (pTexture == nullptr)
	{
		return Load(id);
	}
	return pTexture;
}

Texture* TextureManager::Find(const ResourceID& id)
{
	const auto it = m_ResourcePool.find(id);
	if (it != m_ResourcePool.end())
	{
		return it->second.get();
	}
	return nullptr;
}

Texture* TextureManager::Load(const ResourceID& id)
{
	string pathName = Util::ProcessPathName(id);

	FilePtr file(GFileSys->OpenFile(pathName));
	if (!file) {
		return nullptr;
	}

	std::unique_ptr<Texture> texture(GRenderDevice->CreateTexture(file.get()));

	if (!texture) {
		// log crate texture failed
		return nullptr;
	}

	return m_ResourcePool.emplace(id, std::move(texture)).first->second.get();
}



//
//bool FrameBuffer::SaveRenderTargetToDXT1_R32F(const string& pathName)
//{
//	// ʵ�ֹ��̣�
//	// ��RenderTarget������һ��R32F��ʽ��surface��
//	// �½�һ��R8G8B8��ʽ��surface��R32ת������
//	// ��surface���浽�ڴ��е�����
//	// ���ڴ��е������ΪDXT1��ʽ
//	// ��DXT1��ʽ�������浽�ļ�
//
//
//	IDirect3DSurface9* pSrcRT = m_pFrameBuffer;
//	IDirect3DSurface9* pR32F = nullptr;
//	IDirect3DSurface9* pRGB = nullptr;
//	LPD3DXBUFFER pMemTex = nullptr;
//	IDirect3DDevice9* pDevice = Global::GetRenderer()->GetDevice();
//
//	// ���ڳ����������ִ���������
//	while (1)
//	{
//
//		D3DSURFACE_DESC desc;
//		memset(&desc, 0, sizeof(desc));
//		pSrcRT->GetDesc(&desc);
//		HRESULT hr = pDevice->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &pR32F, nullptr);
//		if (FAILED(hr))
//		{
//			Console::AppendText("Create Off Screen Plain Surface failed!\n");
//			break;
//		}
//
//
//		hr = pDevice->CreateOffscreenPlainSurface(desc.Width, desc.Height, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &pRGB, nullptr);
//		if (FAILED(hr))
//		{
//			Console::AppendText("Create Off Screen Plain Surface failed!\n");
//			break;
//		}
//
//		hr = pDevice->GetRenderTargetData(pSrcRT, pR32F);
//		if (FAILED(hr))
//		{
//			Console::AppendText("Get Render Target failed!\n");
//			break;
//		}
//
//		//D3DXSaveSurfaceToFileA(pathName.c_str(), D3DXIFF_DDS, pR32F, nullptr, nullptr);
//		//break;
//
//		D3DLOCKED_RECT lockedR32, lockedRGB;
//		memset(&lockedR32, 0, sizeof(lockedR32));
//		memset(&lockedRGB, 0, sizeof(lockedRGB));
//		pR32F->LockRect(&lockedR32, nullptr, D3DLOCK_READONLY);
//		pRGB->LockRect(&lockedRGB, nullptr, D3DLOCK_READONLY);
//		assert(lockedR32.Pitch == desc.Width * 4);
//		assert(lockedRGB.Pitch == desc.Width * 4);
//
//		unsigned char* pPixel = (unsigned char*)lockedRGB.pBits;
//		float* pFloat = (float*)lockedR32.pBits;
//		for (uint j = 0; j < desc.Height; j++)
//		{
//			for (uint i = 0; i < desc.Width; i++)
//			{
//				float value = *pFloat++ * 255;
//
//				// �����������뵽����ͨ����
//				// DXT1��ʽgͨ��ӵ�и������Ϣ
//				*pPixel++ = (unsigned char)(value);				// b
//				*pPixel++ = (unsigned char)(value + 0.5f);		// g
//				*pPixel++ = (unsigned char)(value + 0.75f);		// r
//				*pPixel++ = 0;									// x
//			}
//		}
//
//
//		pR32F->UnlockRect();
//		pRGB->UnlockRect();
//
//		pR32F->Release();
//		pR32F = nullptr;
//
//
//		hr = D3DXSaveSurfaceToFileInMemory(&pMemTex, D3DXIFF_DDS, pRGB, nullptr, nullptr);
//		if (FAILED(hr))
//		{
//			Console::AppendText("Save Surface To File I nMemory failed!\n");
//			break;
//		}
//
//		pRGB->Release();
//		pRGB = nullptr;
//
//		LPDIRECT3DTEXTURE9 pTexture = nullptr;
//		hr = D3DXCreateTextureFromFileInMemoryEx(pDevice, pMemTex->GetBufferPointer(), pMemTex->GetBufferSize(), desc.Width, desc.Height,
//			D3DX_DEFAULT, 0, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, D3DX_DEFAULT ,D3DX_DEFAULT , 0, nullptr, nullptr, &pTexture);
//		if (FAILED(hr))
//		{
//			Console::AppendText("Create Texture From File In Memory failed!\n");
//			break;
//		}
//
//		pMemTex->Release();
//		pMemTex = nullptr;
//
//		D3DSURFACE_DESC texDesc;
//		memset(&texDesc, 0, sizeof(texDesc));
//		pTexture->GetLevelDesc(0, &texDesc);
//		assert(texDesc.Format == D3DFMT_DXT1);
//
//		D3DXSaveTextureToFileA(pathName.c_str(), D3DXIFF_DDS, pTexture, nullptr);
//
//		pTexture->Release();
//		return true;
//	}
//
//	if (pR32F != nullptr)
//	{
//		pR32F->Release();
//	}
//	if (pRGB != nullptr)
//	{
//		pRGB->Release();
//	}
//	if (pMemTex != nullptr)
//	{
//		pMemTex->Release();
//	}
//
//	return false;
//}

}
