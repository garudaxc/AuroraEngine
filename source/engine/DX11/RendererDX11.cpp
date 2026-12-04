#include "Core/stdheader.h"
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <wrl/client.h>
#include <DXGI.h>
#include <D3Dcompiler.h>
#include <cstring>
#include <limits>
#include "DX11/FrameReadbackDX11.h"
#include "DX11/GPUBufferDX11.h"
#include "DX11/ShaderProgramDX11.h"
#include "Render/Renderer.h"
#include "Shader/Shader.h"
#include "Core/Log.h"
#include "System/Util.h"
#include "Render/RenderState.h"
#include "stb/stb_image.h"
#include "Resource/FileSystem.h"
#include "DDSTextureLoader.h"
#include "Shader/Shader.h"
#include "PlatformWin.h"

#pragma comment (lib, "d3d11.lib") 
#pragma comment (lib, "DXGI.lib") 
#pragma comment (lib, "d3dcompiler.lib") 
#pragma comment (lib, "DXGUID.lib") 



namespace Aurora
{

	class MyInclude : public ID3DInclude
	{
	public:
		virtual HRESULT DECLSPEC_NOTHROW STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE IncludeType, LPCSTR pFileName, LPCVOID pParentData, LPCVOID* ppData, UINT* pBytes) override;
		virtual HRESULT DECLSPEC_NOTHROW STDMETHODCALLTYPE Close(LPCVOID pData) override { return S_OK; }

		vector<shared_ptr<int8[]>>	mCaches;
		string	mIncludePath;

		String mParameterBufferCode;
		String mParametersCode;
	};
	

	HRESULT MyInclude::Open(D3D_INCLUDE_TYPE IncludeType, LPCSTR pFileName, LPCVOID pParentData, LPCVOID* ppData, UINT* pBytes)
	{
		auto MakeDataBlock = [](const String& code, LPCVOID* ppData, UINT* pBytes)
		{
			uint32 size = static_cast<uint32>(code.size());
			shared_ptr<int8[]> data;
			data.reset(new int8[size]);
			memcpy_s(data.get(), size, code.c_str(), size);
			
			*ppData = data.get();
			*pBytes = size;
			return data;
		};
		
		//
		// if (_stricmp(pFileName, "Replace.shader") == 0) {
		// 	unique_ptr<int8[]> data;
		// 	int32 size = 0;
		//
		// 	ReplaceShaderInclude(data, &size);
		//
		// 	*ppData = data.get();
		// 	*pBytes = size;
		//
		// 	mCaches.push_back(move(data));
		// 	return S_OK;
		// }

		if (_stricmp(pFileName, "ParameterBuffers") == 0)
		{
			if(!mParameterBufferCode.empty())
			{
				auto data = MakeDataBlock(mParameterBufferCode, ppData, pBytes);
				mCaches.push_back(data);				
			}
			
			return S_OK;
		}

		if (_stricmp(pFileName, "Parameters") == 0)
		{
			if(!mParametersCode.empty())
			{
				auto data = MakeDataBlock(mParametersCode, ppData, pBytes);
				mCaches.push_back(data);				
			}
			
			return S_OK;
		}			


		string pathName = mIncludePath + pFileName;
		
		FILE* file = nullptr;
		if (fopen_s(&file, pathName.c_str(), "rb")) {
			GLog->Error("open shader include file %s failed!", pathName.c_str());
			return E_FAIL;
		}

		fseek(file, 0, SEEK_END);
		uint32 size = ftell(file);
		fseek(file, 0, SEEK_SET);

		unique_ptr<int8[]> data(new int8[size + 1]());
		fread_s(data.get(), size, 1, size, file);
		fclose(file);

		//auto encode = Util::GetEncoding(data.get());
		*ppData = data.get();
		*pBytes = size;	

		mCaches.push_back(move(data));
		return S_OK;
	}

	// wchar_t to string
	void Wchar_tToString(std::string& szDst, wchar_t* wchar)
	{
		wchar_t* wText = wchar;
		DWORD dwNum = WideCharToMultiByte(CP_OEMCP, 0, wText, -1, nullptr, 0, nullptr, FALSE);
		char* psText; //
		psText = new char[dwNum];
		WideCharToMultiByte(CP_OEMCP, 0, wText, -1, psText, dwNum, nullptr, FALSE);
		szDst = psText;
		delete[]psText;
	}

	//Converting a WChar string to a Ansi string   
	std::string WChar2Ansi(LPCWSTR pwszSrc)
	{
		int nLen = WideCharToMultiByte(CP_ACP, 0, pwszSrc, -1, nullptr, 0, nullptr, nullptr);
		if (nLen <= 0) return std::string("");
		char* pszDst = new char[nLen];
		if (nullptr == pszDst) return std::string("");
		WideCharToMultiByte(CP_ACP, 0, pwszSrc, -1, pszDst, nLen, nullptr, nullptr);
		pszDst[nLen - 1] = 0;
		std::string strTemp(pszDst);
		delete[] pszDst;
		return strTemp;
	}
	std::string ws2s(std::wstring& inputws)
	{
		return WChar2Ansi(inputws.c_str());
	}

	//Converting a Ansi string to WChar string   
	std::wstring Ansi2WChar(LPCSTR pszSrc, int nLen)
	{
		int nSize = MultiByteToWideChar(CP_ACP, 0, (LPCSTR)pszSrc, nLen, 0, 0);
		if (nSize <= 0) return std::wstring();
		WCHAR* pwszDst = new WCHAR[nSize + 1];
		if (nullptr == pwszDst) return nullptr;
		MultiByteToWideChar(CP_ACP, 0, (LPCSTR)pszSrc, nLen, pwszDst, nSize);
		pwszDst[nSize] = 0;
		if (pwszDst[0] == 0xFEFF) // skip Oxfeff   
			for (int i = 0; i < nSize; i++)
				pwszDst[i] = pwszDst[i + 1];
		std::wstring wcharString(pwszDst);
		delete pwszDst;
		return wcharString;
	}
	std::wstring s2ws(const std::string& s)
	{
		return Ansi2WChar(s.c_str(), s.size());
	}






	Surface::Format FormatD3DToEngine(uint fmt)
	{
		static Surface::Format table[] =
		{
			(Surface::Format)0,					//	= 0,
			(Surface::Format)0,					//	= 1,
			Surface::FMT_A32B32G32R32F,			//	= 2,
			(Surface::Format)0,					//	= 3,
			(Surface::Format)0,					//	= 4,
			(Surface::Format)0,					//	= 5,
			(Surface::Format)0,					//	= 6,
			(Surface::Format)0,					//	= 7,
			(Surface::Format)0,					//	= 8,
			(Surface::Format)0,					//	= 9,
			Surface::FMT_A16B16G16R16F,			//	= 10,
			Surface::FMT_A16B16G16R16,			//	= 11,
			(Surface::Format)0,					//	= 12,
			(Surface::Format)0,					//	= 13,
			(Surface::Format)0,					//	= 14,
			(Surface::Format)0,					//	= 15,
			(Surface::Format)0,					//	= 16,
			(Surface::Format)0,					//	= 17,
			(Surface::Format)0,					//	= 18,
			(Surface::Format)0,					//	= 19,
			(Surface::Format)0,					//	= 20,
			(Surface::Format)0,					//	= 21,
			(Surface::Format)0,					//	= 22,
			(Surface::Format)0,					//	= 23,
			(Surface::Format)0,					//	= 24,
			(Surface::Format)0,					//	= 25,
			(Surface::Format)0,					//	= 26,
			(Surface::Format)0,					//	= 27,
			Surface::FMT_R8G8B8A8,				//	= 28,
			Surface::FMT_R8G8B8A8_SRGB,			//	= 29,
			(Surface::Format)0,					//	= 30,
			(Surface::Format)0,					//	= 31,
			(Surface::Format)0,					//	= 32,
			(Surface::Format)0,					//	= 33,
			(Surface::Format)0,					//	= 34,
			(Surface::Format)0,					//	= 35,
			(Surface::Format)0,					//	= 36,
			(Surface::Format)0,					//	= 37,
			(Surface::Format)0,					//	= 38,
			(Surface::Format)0,					//	= 39,
			(Surface::Format)0,					//	= 40,
			Surface::FMT_R32F,					//	= 41,	
			(Surface::Format)0,					//	= 42,
			(Surface::Format)0,					//	= 43,
			(Surface::Format)0,					//	= 44,
			Surface::FMT_D24S8,					//	= 45,
			(Surface::Format)0,					//	= 46,
			(Surface::Format)0,					//	= 47,
			(Surface::Format)0,					//	= 48,
			(Surface::Format)0,					//	= 49,
			(Surface::Format)0,					//	= 50,
			(Surface::Format)0,					//	= 51,
			(Surface::Format)0,					//	= 52,
			(Surface::Format)0,					//	= 53,
			Surface::FMT_R16F,					//	= 54,
			Surface::FMT_D16,					//	= 55,
			(Surface::Format)0,					//	= 56,	
		};

		return fmt < ARRAYSIZE(table) ? table[fmt] : Surface::FMT_NULL;
	}

	DXGI_FORMAT FormatEngineToD3D(Surface::Format fmt)
	{
		static DXGI_FORMAT table[] =
		{
			DXGI_FORMAT_R32G32B32A32_FLOAT,
			DXGI_FORMAT_R16G16B16A16_FLOAT,
			DXGI_FORMAT_R16G16B16A16_UNORM,
			DXGI_FORMAT_R8G8B8A8_UNORM,
			DXGI_FORMAT_R32_FLOAT,
			DXGI_FORMAT_R32_TYPELESS,
			DXGI_FORMAT_R16_FLOAT,
			DXGI_FORMAT_D24_UNORM_S8_UINT,
			DXGI_FORMAT_D16_UNORM,
			DXGI_FORMAT_UNKNOWN,
			DXGI_FORMAT_UNKNOWN,
			DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
		};

		return table[(int)fmt];
	}



	class D3D11Mapping
	{
	public:

		static D3D11_PRIMITIVE_TOPOLOGY PrimitiveTopology(RenderOperator::EPrimitiveType priType);
	};




	D3D11_PRIMITIVE_TOPOLOGY D3D11Mapping::PrimitiveTopology(RenderOperator::EPrimitiveType priType)
	{
		switch (priType)
		{
		case Aurora::RenderOperator::POINT_LIST:
			return D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
		case Aurora::RenderOperator::PT_LINELIST:
			return D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
		case Aurora::RenderOperator::PT_LINESTRIP:
			return D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
		case Aurora::RenderOperator::PT_TRIANGLELIST:
			return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		case Aurora::RenderOperator::PT_TRIANGLESTRIP:
			return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
		default:
			assert(0);
			return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		}
	}


	// for debug
	enum RESOURCE_FLAG:int32
	{
		RESOURCE_FLAG_SHADER	= 0x01000000,
		RESOURCE_FLAG_BUFFER	= 0x02000000,
		RESOURCE_FLAG_TEXTURE	= 0x04000000,
		RESOURCE_FLAG_SAMPLER	= 0x08000000
	};

	enum SHADER_FLAG :int32
	{
		SHADER_FLAG_VERTEX		= 0x00010000,
		SHADER_FLAG_PIXEL		= 0x00020000,
		SHADER_FLAG_GEOMETRY	= 0x00040000,
	};

	using Microsoft::WRL::ComPtr;

	class RendererDx11 : public IRenderDevice
	{
	public:
		
		RendererDx11();
		~RendererDx11(void) override;

		GPUShaderObject* CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader) override;

		Texture* CreateTexture(File* file) override;

		Texture* CreateTexture(Texture::Type type, const Texture::Desc& desc) override;
		std::unique_ptr<Texture> CreateTexture2D(const Texture::Desc& desc, const Texture::InitialData& data) override;

		RenderTarget* CreateRenderTarget(const RenderTarget::Desc& desc) override;


		void Clear(int clearMask, const Color& clearColor = Color::BLUE, float fDepth = 1.0f, uint8 nStencil = 0) override;

		bool Present() override;
		bool ResizeFrameBuffer(uint width, uint height) override;
		void Shutdown() override;

		RenderTarget* GetFrameBuffer() override;
		RenderTarget* GetDepthStencil() override;


		void SetRenderTarget(uint idx, RenderTarget* pRenderTarget) override;
		void SetDepthStencil(RenderTarget* pDepthStencil) override;

		void SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil) override;

		void ExecuteOperator(const RenderOperator& op) override;

		void GetFrameBufferSize(uint& nWidth, uint& nHeight) override;

		void SetViewport(int x, int y, uint width, uint height) override;
		void BindGraphicsProgram(uint32 program) override;

		void BindVertexShader(GPUShaderObject* shaderHandle) override;
		void BindPixelShader(GPUShaderObject* shaderHandle) override;

		Handle CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings) override;
		void BindTexture(Handle binding, Texture* texture) override;
		Handle CreateShaderSamplerBinding(GPUShaderObject* shaderHandle, const char* name) override;
		bool SetSampler(Handle binding, const SamplerDesc* desc) override;

		ID3D11InputLayout* GetOrCreateVertexLayout(const vector<VertexLayoutItem>& layoutItems,
			const vector<uint8_t>* bytecode = nullptr);
		void ExecuteOperator(const RenderOperator& op, ID3D11InputLayout* layout);


		Handle CreateVertexBufferHandle(const void* data, int32 size);
		Handle CreateIndexBufferHandle(const void* data, int32 size);

		CGPUGeometryBuffer* CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory) override;
		std::unique_ptr<CGPUGeometryBuffer> CreateGeometryBuffer(const CGeometry* geometry, CVertexFactory* vertexFactory,
			const GeometryBufferDesc& desc) override;
		std::unique_ptr<GPUBuffer> CreateBuffer(const GPUBufferDesc& desc, const void* initialData = nullptr) override;
		bool UpdateBuffer(GPUBuffer& buffer, const void* data, size_t byteSize) override;
		bool ReadBuffer(const GPUBuffer& buffer, void* destination, size_t byteSize) override;
		
		GPUShaderParameterBuffer* CreateShaderParameterBuffer(CShaderParameterBuffer* InBuffer) override;

		void UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData) override;

		RenderStateObject* CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend, BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable) override;
		
		void BindBlendState(RenderStateObject* handle, const Color& BlendFactor) override;

		RenderStateObject* CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode, FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable) override;
		
		void BindRasterizerState(RenderStateObject* handle) override;
		bool SetRasterizerState(const RasterizerDesc& desc) override;

	private:
		vector<pair<RasterizerDesc, std::unique_ptr<RenderStateObject>>> rasterizerStates_;
		vector<pair<SamplerDesc, ComPtr<ID3D11SamplerState>>> samplerStates_;
	};

	

	static RendererDx11 GRendererDx11;

	ID3D11Device* D3D11Device = nullptr;

	ID3D11DeviceContext* ImmediateContext = nullptr;
	static IDXGISwapChain* SwapChain = nullptr;


	static ComPtr<ID3D11RenderTargetView> RenderTargetView;
	static ComPtr<ID3D11DepthStencilView> DepthStencilView;
	static uint FrameBufferWidth = 0;
	static uint FrameBufferHeight = 0;
	static uint64 DeviceGeneration = 0;

	std::uint64_t GetDeviceGenerationDX11()
	{
		return DeviceGeneration;
	}

	struct DeviceState11
	{
		ID3D11RenderTargetView* rts[4];
		ID3D11DepthStencilView* ds;
	};


	static DeviceState11 GDeviceState;

	struct Dx11TextureBind
	{
		ID3D11Resource* pTexture;
		union
		{
			ID3D11RenderTargetView* pRTView;
			ID3D11DepthStencilView* pDSView;
		};
	};
	

	
	class GPUShaderObjectDX11 : public GPUShaderObject
	{
	public:
		struct SReferenceBufferInfo
		{
			int32 Slot;
			class GPUShaderParameterBufferDX11*	Buffer = nullptr;
		};
		
		~GPUShaderObjectDX11() override;
		
		string Name;

		ID3D11VertexShader* VertexShader = nullptr;
		ID3D11PixelShader* PixelShader = nullptr;			
		ID3D11ShaderReflection* Reflector = nullptr;
		vector<int32>	constBuffers;

		class GPUShaderParameterBufferDX11*		ParameterBuffer = nullptr;

		Array<SReferenceBufferInfo>	ReferencedBuffers;
	};

	class CGPUGeometryBufferDX11 : public CGPUGeometryBuffer
	{
	public:

		~CGPUGeometryBufferDX11() override = default;

		GPUBuffer* GetVertexBuffer() override { return mVertexBuffer.get(); }
		const GPUBuffer* GetVertexBuffer() const override { return mVertexBuffer.get(); }

		std::unique_ptr<GPUBufferDX11> mVertexBuffer;
		std::unique_ptr<GPUBufferDX11> mIndexBuffer;
		ComPtr<ID3D11InputLayout> mLayout;
	};

	
	struct ShaderParameterBindInfo
	{
		string	Name;
		int32	Offset;
		int32	Size;
		void* Source;
	};


	struct GPUShaderParameterBufferDX11 : public GPUShaderParameterBuffer
	{
		~GPUShaderParameterBufferDX11()
		{
			if (D3DBuffer)
				D3DBuffer->Release();
		}

		string	Name;
		int32	Slot = 0;
		int32	Size = 0;
		ID3D11Buffer* D3DBuffer = nullptr;

		vector<ShaderParameterBindInfo>	Bindings;

		String HLSLCode;
	};
	

	CGPUGeometryBufferDX11* AsDX11Type(CGPUGeometryBuffer* InBase)
	{
		return static_cast<CGPUGeometryBufferDX11*>(InBase);
	}

	GPUShaderObjectDX11* AsDX11Type(GPUShaderObject* InBase)
	{
		return static_cast<GPUShaderObjectDX11*>(InBase);
	}	

	GPUShaderObjectDX11::~GPUShaderObjectDX11()
	{
		delete ParameterBuffer;
		if (Reflector)
			Reflector->Release();
		if (PixelShader)
			PixelShader->Release();
		if (VertexShader)
			VertexShader->Release();
	}

	static void ReleaseFrameBuffer()
	{
		ImmediateContext->OMSetRenderTargets(0, nullptr, nullptr);
		GDeviceState = {};
		DepthStencilView.Reset();
		RenderTargetView.Reset();
		FrameBufferWidth = 0;
		FrameBufferHeight = 0;
	}

	static bool CreateFrameBuffer(uint width, uint height)
	{
		ComPtr<ID3D11Texture2D> backBuffer;
		HRESULT hr = SwapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()));
		if (FAILED(hr))
		{
			GLog->Error("DX11 GetBuffer failed: 0x%08lX", hr);
			return false;
		}

		ComPtr<ID3D11RenderTargetView> target;
		hr = D3D11Device->CreateRenderTargetView(backBuffer.Get(), nullptr, target.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 CreateRenderTargetView failed: 0x%08lX", hr);
			return false;
		}

		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

		ComPtr<ID3D11Texture2D> depth;
		hr = D3D11Device->CreateTexture2D(&desc, nullptr, depth.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 depth texture creation failed for %ux%u: 0x%08lX", width, height, hr);
			return false;
		}

		ComPtr<ID3D11DepthStencilView> depthView;
		hr = D3D11Device->CreateDepthStencilView(depth.Get(), nullptr, depthView.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 CreateDepthStencilView failed: 0x%08lX", hr);
			return false;
		}

		RenderTargetView = std::move(target);
		DepthStencilView = std::move(depthView);
		GDeviceState.rts[0] = RenderTargetView.Get();
		GDeviceState.ds = DepthStencilView.Get();
		ImmediateContext->OMSetRenderTargets(1, GDeviceState.rts, GDeviceState.ds);
		GRendererDx11.SetViewport(0, 0, width, height);
		FrameBufferWidth = width;
		FrameBufferHeight = height;
		return true;
	}

	bool CreateDX11Device(CScreen* InScreen)
	{
		const RectSize size = InScreen->GetSize();
		DXGI_SWAP_CHAIN_DESC desc{};
		desc.BufferCount = 1;
		desc.BufferDesc.Width = size.Width;
		desc.BufferDesc.Height = size.Height;
		desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		desc.OutputWindow = GetHWNDFromScreen(InScreen);
		desc.SampleDesc.Count = 1;
		desc.Windowed = TRUE;

		const D3D_FEATURE_LEVEL featureLevels[] = {
			D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
			D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
		};
		const D3D_DRIVER_TYPE drivers[] = {
			D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP, D3D_DRIVER_TYPE_REFERENCE,
		};
		UINT flags = 0;
#ifdef _DEBUG
		flags = D3D11_CREATE_DEVICE_DEBUG;
#endif

		D3D_FEATURE_LEVEL featureLevel{};
		HRESULT hr = E_FAIL;
		for (const auto driver : drivers)
		{
			ComPtr<IDXGISwapChain> swapChain;
			ComPtr<ID3D11Device> device;
			ComPtr<ID3D11DeviceContext> context;
			auto create = [&](UINT firstFeatureLevel)
			{
				return D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, flags,
					featureLevels + firstFeatureLevel, ARRAYSIZE(featureLevels) - firstFeatureLevel,
					D3D11_SDK_VERSION, &desc, swapChain.ReleaseAndGetAddressOf(),
					device.ReleaseAndGetAddressOf(), &featureLevel, context.ReleaseAndGetAddressOf());
			};

			hr = create(0);
			if (hr == DXGI_ERROR_SDK_COMPONENT_MISSING && flags != 0)
			{
				GLog->Warning("DX11 debug layer is unavailable. Retrying without it.");
				flags = 0;
				hr = create(0);
			}
			if (hr == E_INVALIDARG)
				hr = create(1); // Older D3D11 runtimes do not accept feature level 11.1.

			if (SUCCEEDED(hr))
			{
				SwapChain = swapChain.Detach();
				D3D11Device = device.Detach();
				ImmediateContext = context.Detach();
				break;
			}
			GLog->Warning("DX11 device creation failed for driver %d: 0x%08lX", driver, hr);
		}

		if (FAILED(hr))
		{
			GLog->Error("DX11 device and swap chain creation failed: 0x%08lX", hr);
			return false;
		}

		if (!CreateFrameBuffer(size.Width, size.Height))
		{
			GRendererDx11.Shutdown();
			return false;
		}

		GLog->Info("D3D11 device created with feature level %u.%u",
			static_cast<unsigned>(featureLevel) >> 12, (static_cast<unsigned>(featureLevel) >> 8) & 0xf);
		GRenderDevice = &GRendererDx11;
		GActiveRendererType = RendererType::DirectX11;
		return true;
	}

	RendererDx11::RendererDx11()
	{
	}

	RendererDx11::~RendererDx11(void)
	{
	}


	String GenerateParameterHLSLCode(const Array<ShaderParameterBase*>& Parameters)
	{		
		auto ParameterTypeString = [](ShaderParameterBase::ShaderParameterType type)
		{			
			switch (type)
			{
			case ShaderParameterBase::FLOAT:
				return "float";
			case ShaderParameterBase::FLOAT2:
				return "float2";
			case ShaderParameterBase::FLOAT3:
				return "float3";
			case ShaderParameterBase::FLOAT4:
				return "float4";
			case ShaderParameterBase::MATRIX4X4:
				return "float4x4";
			case ShaderParameterBase::INVALID:
				assert(0);
			}

			return "error type";
		};

		StringStream stream;

		stream << "// Generate Parameter Code\n";
		
		for(auto& Parameter : Parameters)
		{
			stream << '\t' << ParameterTypeString(Parameter->GetType()) << ' ' << Parameter->mName << ";\n";
		}

		stream << "\n";		

		return stream.str();
	}


	GPUShaderParameterBufferDX11* CollectShaderParameters(ID3D11ShaderReflection* InReflector, const String& InName, CShaderParameterContainer* InParameterContainer)
	{
		D3D11_SHADER_DESC shaderDesc;
		InReflector->GetDesc(&shaderDesc);

		const bool logShaderInfo = true;
		if(logShaderInfo)
		{			
			GLog->Info("shader %s info :", InName.c_str());
			GLog->Info("ConstantBuffers num %d", shaderDesc.ConstantBuffers);

			for(int Index = 0; Index < shaderDesc.ConstantBuffers; Index++)
			{
				D3D11_SHADER_BUFFER_DESC desc;
				auto Item = InReflector->GetConstantBufferByIndex(Index);
				Item->GetDesc(&desc);

				GLog->Info("\tconst buffer %d : name %s Variables num %d", Index, desc.Name, desc.Variables);

				for(int VariableIndex = 0; VariableIndex < desc.Variables; VariableIndex++)
				{
					auto Variable = Item->GetVariableByIndex(VariableIndex);
					D3D11_SHADER_VARIABLE_DESC VariableDesc;
					Variable->GetDesc(&VariableDesc);

					GLog->Info("\t\t variable %d : name %s", VariableIndex, VariableDesc.Name);
				}
			}
			
			GLog->Info("BoundResources num %d", shaderDesc.BoundResources);

			for(int Index = 0; Index < shaderDesc.BoundResources; Index++)
			{
				D3D11_SHADER_INPUT_BIND_DESC desc;
				HRESULT hr = InReflector->GetResourceBindingDesc(Index, &desc);

				GLog->Info("\tBoundResources %d :name %s", Index, desc.Name);				
			}			
			
			GLog->Info("InputParameters num %d", shaderDesc.InputParameters);
		}
		
		auto constBuffer = InReflector->GetConstantBufferByName(InName.c_str());

		D3D11_SHADER_BUFFER_DESC desc;
		if (FAILED(constBuffer->GetDesc(&desc))) {
			// GLog->Error("can't find shader const buffer by name \"%s\"", InName.c_str());
			return nullptr;
		}

		D3D11_SHADER_INPUT_BIND_DESC bindDesc;
		if (FAILED(InReflector->GetResourceBindingDescByName(InName.c_str(), &bindDesc))) {
			GLog->Error("GetResourceBindingDescByName failed! bind name : %s", InName.c_str());
			return nullptr;
		}
		
		D3D11_BUFFER_DESC cbDesc;
		cbDesc.ByteWidth = desc.Size;
		cbDesc.Usage = D3D11_USAGE_DYNAMIC;
		cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		cbDesc.MiscFlags = 0;
		cbDesc.StructureByteStride = 0;

		ID3D11Buffer* d3DBuffer = nullptr;
		if (FAILED(D3D11Device->CreateBuffer(&cbDesc, nullptr, &d3DBuffer))) {
			GLog->Error("create shader const buffer failed! shader : %s", InName.c_str());
			return nullptr;
		}

		auto GPUShaderParameterBuffer = new GPUShaderParameterBufferDX11();
		GPUShaderParameterBuffer->Name = InName;
		GPUShaderParameterBuffer->Slot = bindDesc.BindPoint;
		GPUShaderParameterBuffer->Size = desc.Size;
		GPUShaderParameterBuffer->D3DBuffer = d3DBuffer;

		InParameterContainer->mBufferMemory.resize((int)desc.Size);
		
		for(auto& Parameter : InParameterContainer->mParameterBindings) {

			const string& ParameterName = Parameter->mName;
			auto variable = constBuffer->GetVariableByName(ParameterName.c_str());

			D3D11_SHADER_VARIABLE_DESC varDesc;
			if (FAILED(variable->GetDesc(&varDesc))) {
				GLog->Info("can't find shader variable by name \"%s\" in buffer %s of shader %s",
					ParameterName.c_str(), InName.c_str(), InName.c_str());
				continue;
			}

			//if (!(varDesc.uFlags & D3D_SVF_USED)) {
			//	continue;
			//}

			// assert(varDesc.StartOffset < MaxValueOfType<decltype(Parameter->mOffset)>());
			// assert(varDesc.Size < MaxValueOfType<decltype(Parameter->mSizeInByte)>());
			
			Parameter->mOffset = static_cast<decltype(Parameter->mOffset)>(varDesc.StartOffset);
			Parameter->mSizeInByte = static_cast<decltype(Parameter->mSizeInByte)>(varDesc.Size);			
		}

		return GPUShaderParameterBuffer;
	}
	


	static std::unique_ptr<GPUShaderObjectDX11> CreateStageFromBytecode(
		bool vertex, const std::string& name, const void* bytes, size_t size)
	{
		auto obj = std::make_unique<GPUShaderObjectDX11>();
		obj->Name = name;
		const HRESULT result = vertex
			? D3D11Device->CreateVertexShader(bytes, size, nullptr, &obj->VertexShader)
			: D3D11Device->CreatePixelShader(bytes, size, nullptr, &obj->PixelShader);
		if (FAILED(result))
		{
			GLog->Error("DX11 shader creation failed for '%s': 0x%08lX", name.c_str(), result);
			return {};
		}
		return obj;
	}

	std::unique_ptr<GPUShaderObject> CreateShaderStageDX11(
		bool vertex, const std::string& name, const std::vector<uint8_t>& bytecode)
	{
		return CreateStageFromBytecode(vertex, name, bytecode.data(), bytecode.size());
	}

	GPUShaderObject* RendererDx11::CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader)
	{
		vector<D3D_SHADER_MACRO> macros;
		for (auto it = code.defines.begin(); it != code.defines.end(); ++it) {
			D3D_SHADER_MACRO m = { it->first.c_str(), it->second.c_str() };
			macros.push_back(m);
		}
		D3D_SHADER_MACRO m = { nullptr, nullptr };
		macros.push_back(m);
		
		String ParameterCode;
		if(InShader && !InShader->mParameterBindings.empty())
		{
			ParameterCode = GenerateParameterHLSLCode(InShader->mParameterBindings);
		}

		String ParameterBufferCode;
		if(InShader && !InShader->mParameterBuffers.empty())
		{
			StringStream stream;
			for(auto ParameterBuffer : InShader->mParameterBuffers)
			{
				auto GPUBuffer = static_cast<GPUShaderParameterBufferDX11*>(ParameterBuffer->mGPUBuffer);
				assert(GPUBuffer);
				stream << GPUBuffer->HLSLCode << endl;
			}

			ParameterBufferCode = stream.str();
		}

		const char* target = nullptr;
		switch (code.type)
		{
		case BaseShader::VERTEX_SHADER:
			target = "vs_4_0";
			break;
		case BaseShader::PIXEL_SHADER:
			target = "ps_4_0";
			break;
		default:
			GLog->Error("DX11 shader '%s' has an unsupported stage: %d", code.name.c_str(), code.type);
			return nullptr;
		}

		UINT flags = 0;
#ifdef _DEBUG
		flags = D3DCOMPILE_DEBUG;
#endif
		MyInclude include;
		include.mIncludePath = Util::GetPath(code.name);
		include.mParametersCode = ParameterCode;
		include.mParameterBufferCode = ParameterBufferCode;

		ComPtr<ID3DBlob> bytecode;
		ComPtr<ID3DBlob> errors;
		HRESULT hr = D3DCompile(code.text.data(), code.text.size(), code.name.c_str(),
			macros.data(), &include, "Main", target, flags, 0, bytecode.GetAddressOf(), errors.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 compilation failed for '%s': 0x%08lX", code.name.c_str(), hr);
			if (errors)
				GLog->Error("%s", static_cast<const char*>(errors->GetBufferPointer()));
			return nullptr;
		}

		auto obj = CreateStageFromBytecode(code.type == BaseShader::VERTEX_SHADER, code.name,
			bytecode->GetBufferPointer(), bytecode->GetBufferSize());
		if (!obj)
			return nullptr;

		hr = D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
			IID_ID3D11ShaderReflection, reinterpret_cast<void**>(&obj->Reflector));
		if (FAILED(hr))
		{
			GLog->Error("DX11 shader reflection failed for '%s': 0x%08lX", code.name.c_str(), hr);
			return nullptr;
		}

		if (InShader)
		{
			obj->ParameterBuffer = CollectShaderParameters(obj->Reflector, "$Globals", InShader);
			InShader->mGPUBuffer = obj->ParameterBuffer;
		}

		if(InShader && !InShader->mParameterBuffers.empty())
		{
			for(auto ParameterBuffer : InShader->mParameterBuffers)
			{
				auto GPUBuffer = static_cast<GPUShaderParameterBufferDX11*>(ParameterBuffer->mGPUBuffer);
				assert(GPUBuffer);

				auto ConstBuffer = obj->Reflector->GetConstantBufferByName(GPUBuffer->Name.c_str());
				if(ConstBuffer == nullptr)
				{
					continue;
				}

				D3D11_SHADER_BUFFER_DESC desc;
				if (FAILED(ConstBuffer->GetDesc(&desc))) {
					continue;
				}
				
				D3D11_SHADER_INPUT_BIND_DESC bindDesc;
				if (FAILED(obj->Reflector->GetResourceBindingDescByName(GPUBuffer->Name.c_str(), &bindDesc))) {
					continue;
				}			

				GPUShaderObjectDX11::SReferenceBufferInfo RefBuffer = {(int32)bindDesc.BindPoint, GPUBuffer};
				obj->ReferencedBuffers.push_back(RefBuffer);
			}
		}

		return obj.release();
	}
	

	static Handle FindShaderBinding(GPUShaderObject* shaderHandle, const char* name,
		D3D_SHADER_INPUT_TYPE type, int32 resourceFlag)
	{
		if (!shaderHandle || !name || !*name)
			return -1;

		const auto* shader = AsDX11Type(shaderHandle);
		D3D11_SHADER_INPUT_BIND_DESC desc{};
		if (!shader->Reflector || FAILED(shader->Reflector->GetResourceBindingDescByName(name, &desc)) || desc.Type != type)
		{
			GLog->Error("Shader %s has no matching resource binding for %s", shader->Name.c_str(), name);
			return -1;
		}

		const auto stage = shader->VertexShader ? SHADER_FLAG_VERTEX : SHADER_FLAG_PIXEL;
		return static_cast<Handle>(desc.BindPoint) | resourceFlag | stage;
	}

	Handle RendererDx11::CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings)
	{
		return FindShaderBinding(shaderHandle, bindings.Name.c_str(), D3D_SIT_TEXTURE, RESOURCE_FLAG_TEXTURE);
	}

	Handle RendererDx11::CreateShaderSamplerBinding(GPUShaderObject* shaderHandle, const char* name)
	{
		return FindShaderBinding(shaderHandle, name, D3D_SIT_SAMPLER, RESOURCE_FLAG_SAMPLER);
	}

	int ShaderResourceBindingDX11(bool vertex, ShaderResourceKindDX11 kind, uint32_t slot)
	{
		return static_cast<Handle>(slot) |
			(kind == ShaderResourceKindDX11::Sampler ? RESOURCE_FLAG_SAMPLER : RESOURCE_FLAG_TEXTURE) |
			(vertex ? SHADER_FLAG_VERTEX : SHADER_FLAG_PIXEL);
	}

	bool RendererDx11::SetSampler(Handle binding, const SamplerDesc* desc)
	{
		if (binding < 0 || !(binding & RESOURCE_FLAG_SAMPLER))
			return false;

		ID3D11SamplerState* state = nullptr;
		if (desc)
		{
			auto cached = std::find_if(samplerStates_.begin(), samplerStates_.end(),
				[&](const auto& item) { return item.first == *desc; });
			if (cached != samplerStates_.end())
				state = cached->second.Get();
			else
			{
				const auto address = [](TextureAddress mode) {
					return mode == TextureAddress::Clamp ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
				};
				D3D11_SAMPLER_DESC native{};
				native.Filter = desc->filter == TextureFilter::Point ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
				native.AddressU = address(desc->addressU);
				native.AddressV = address(desc->addressV);
				native.AddressW = address(desc->addressW);
				native.MaxAnisotropy = 1;
				native.ComparisonFunc = D3D11_COMPARISON_NEVER;
				native.MaxLOD = D3D11_FLOAT32_MAX;

				ComPtr<ID3D11SamplerState> sampler;
				const HRESULT hr = D3D11Device->CreateSamplerState(&native, sampler.GetAddressOf());
				if (FAILED(hr))
				{
					GLog->Error("DX11 sampler creation failed: 0x%08lX", hr);
					return false;
				}
				state = sampler.Get();
				samplerStates_.emplace_back(*desc, std::move(sampler));
			}
		}

		const UINT slot = binding & 0xffff;
		if (binding & SHADER_FLAG_VERTEX)
			ImmediateContext->VSSetSamplers(slot, 1, &state);
		if (binding & SHADER_FLAG_PIXEL)
			ImmediateContext->PSSetSamplers(slot, 1, &state);
		return true;
	}

	void RendererDx11::SetViewport(int x, int y, uint width, uint height)
	{
		D3D11_VIEWPORT vp = {};
		vp.TopLeftX = static_cast<float>(x);
		vp.TopLeftY = static_cast<float>(y);
		vp.Width = static_cast<float>(width);
		vp.Height = static_cast<float>(height);
		vp.MinDepth = 0.f;
		vp.MaxDepth = 1.f;
		ImmediateContext->RSSetViewports(1, &vp);
	}

	void RendererDx11::BindGraphicsProgram(uint32 /*program*/)
	{
	}

	void RendererDx11::BindVertexShader(GPUShaderObject* shaderHandle)
	{
		assert(shaderHandle != nullptr);
		auto shader = AsDX11Type(shaderHandle);
		assert(shader->VertexShader != nullptr);

		ImmediateContext->VSSetShader(shader->VertexShader, nullptr, 0);

		if(shader->ParameterBuffer)
		{
			auto binding = shader->ParameterBuffer;
			ImmediateContext->VSSetConstantBuffers(binding->Slot, 1, &binding->D3DBuffer);			
		}

		for(auto& ReferenceBuffer : shader->ReferencedBuffers)
		{
			auto binding = ReferenceBuffer.Buffer;
			ImmediateContext->VSSetConstantBuffers(ReferenceBuffer.Slot, 1, &binding->D3DBuffer);
		}

		// for (int i = 0; i < shader->constBuffers.size(); i++) {
		// 	BindVertexShaderParameter(shader->constBuffers[i]);
		// }
	}

	void RendererDx11::BindPixelShader(GPUShaderObject* shaderHandle)
	{
		if (!shaderHandle)
		{
			ImmediateContext->PSSetShader(nullptr, nullptr, 0);
			return;
		}
		auto shader = AsDX11Type(shaderHandle);
		assert(shader->PixelShader != nullptr);

		ImmediateContext->PSSetShader(shader->PixelShader, nullptr, 0);

		
		if(shader->ParameterBuffer)
		{
			auto binding = shader->ParameterBuffer;
			ImmediateContext->PSSetConstantBuffers(binding->Slot, 1, &binding->D3DBuffer);
		}

		for(auto& ReferenceBuffer : shader->ReferencedBuffers)
		{
			auto binding = ReferenceBuffer.Buffer;
			ImmediateContext->PSSetConstantBuffers(ReferenceBuffer.Slot, 1, &binding->D3DBuffer);
		}

		// for (int i = 0; i < shader->constBuffers.size(); i++) {
		// 	BindPixelShaderParameter(shader->constBuffers[i]);
		// }
	}



	class SampledTextureDx11 final : public Texture
	{
	public:
		SampledTextureDx11(const Desc& desc, Type type, ComPtr<ID3D11ShaderResourceView> view)
			: Texture(desc), view_(std::move(view))
		{
			type_ = type;
			HALHandle = view_.Get();
		}

	private:
		ComPtr<ID3D11ShaderResourceView> view_;
	};

	std::unique_ptr<Texture> RendererDx11::CreateTexture2D(const Texture::Desc& desc, const Texture::InitialData& data)
	{
		if (!data.pixels || desc.nWidth == 0 || desc.nHeight == 0 ||
			desc.nWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || desc.nHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
			desc.nMipLevels != 1 || desc.nDepth != 1 || desc.nUsage != Surface::USAGE_DEFAULT || desc.bDynamic || desc.bMultiSample ||
			(desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_R8G8B8A8_SRGB))
			return {};

		const uint rowBytes = desc.nWidth * Surface::GetStride(desc.nFormat);
		const uint64 requiredSize = uint64(desc.nHeight - 1) * data.rowPitch + rowBytes;
		if (data.rowPitch < rowBytes || data.size < requiredSize)
			return {};

		D3D11_TEXTURE2D_DESC native{};
		native.Width = desc.nWidth;
		native.Height = desc.nHeight;
		native.MipLevels = 1;
		native.ArraySize = 1;
		native.Format = FormatEngineToD3D(desc.nFormat);
		native.SampleDesc.Count = 1;
		native.Usage = D3D11_USAGE_IMMUTABLE;
		native.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		const D3D11_SUBRESOURCE_DATA initial{data.pixels, data.rowPitch, 0};

		ComPtr<ID3D11Texture2D> texture;
		ComPtr<ID3D11ShaderResourceView> view;
		if (FAILED(D3D11Device->CreateTexture2D(&native, &initial, texture.GetAddressOf())) ||
			FAILED(D3D11Device->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf())))
			return {};

		return std::make_unique<SampledTextureDx11>(desc, Texture::TP_2D, std::move(view));
	}

	Texture* RendererDx11::CreateTexture(File* file)
	{
		const auto size = file->Size();
		if (!size || size > (std::numeric_limits<int>::max)())
			return nullptr;
		vector<uint8> bytes(size);
		if (!file->Read(bytes.data(), static_cast<int>(size)))
			return nullptr;

		if (Util::GetFileNameExt(file->Pathname()) == "dds")
		{
			ComPtr<ID3D11Resource> resource;
			ComPtr<ID3D11ShaderResourceView> view;
			if (FAILED(DirectX::CreateDDSTextureFromMemory(D3D11Device, bytes.data(), bytes.size(),
				resource.GetAddressOf(), view.GetAddressOf(), 0, nullptr)))
			{
				GLog->Error("create texture from %s failed!", file->Pathname().c_str());
				return nullptr;
			}

			D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
			view->GetDesc(&viewDesc);
			if (viewDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D &&
				viewDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURECUBE)
				return nullptr;

			ComPtr<ID3D11Texture2D> texture;
			if (FAILED(resource.As(&texture)))
				return nullptr;
			D3D11_TEXTURE2D_DESC native{};
			texture->GetDesc(&native);
			Texture::Desc desc{};
			desc.nWidth = native.Width;
			desc.nHeight = native.Height;
			desc.nDepth = 1;
			desc.nMipLevels = native.MipLevels;
			desc.nFormat = FormatD3DToEngine(native.Format);
			desc.bMultiSample = native.SampleDesc.Count > 1;
			desc.bDynamic = native.Usage == D3D11_USAGE_DYNAMIC;
			const auto type = viewDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE ? Texture::TP_CUBE : Texture::TP_2D;
			return new SampledTextureDx11(desc, type, std::move(view));
		}

		int width = 0, height = 0, channels = 0;
		const std::unique_ptr<uint8, decltype(&stbi_image_free)> pixels(
			stbi_load_from_memory(bytes.data(), static_cast<int>(size), &width, &height, &channels, STBI_rgb_alpha),
			&stbi_image_free);
		std::unique_ptr<Texture> texture;
		if (pixels && width > 0 && height > 0)
		{
			Texture::Desc desc{};
			desc.nWidth = width;
			desc.nHeight = height;
			desc.nDepth = desc.nMipLevels = 1;
			desc.nFormat = Surface::FMT_R8G8B8A8;
			const uint rowPitch = static_cast<uint>(width) * 4;
			texture = CreateTexture2D(desc, {pixels.get(), size_t(rowPitch) * height, rowPitch});
		}
		if (!texture)
			GLog->Error("create texture from %s failed!", file->Pathname().c_str());
		return texture.release();
	}

	void RendererDx11::BindTexture(Handle binding, Texture* texture)
	{
		if (binding < 0 || !(binding & RESOURCE_FLAG_TEXTURE))
			return;

		const UINT slot = binding & 0xffff;
		auto* view = texture ? static_cast<ID3D11ShaderResourceView*>(texture->HALHandle) : nullptr;
		if (binding & SHADER_FLAG_VERTEX)
			ImmediateContext->VSSetShaderResources(slot, 1, &view);
		if (binding & SHADER_FLAG_PIXEL)
			ImmediateContext->PSSetShaderResources(slot, 1, &view);
	}

	Texture* RendererDx11::CreateTexture(Texture::Type, const Texture::Desc&)
	{
		return nullptr;
	}

	RenderTarget* RendererDx11::CreateRenderTarget(const RenderTarget::Desc& desc)
	{		
		RenderTarget* pRT = new RenderTarget(desc);

		D3D11_TEXTURE2D_DESC rtDesc;
		ZeroMemory(&rtDesc, sizeof(D3D11_TEXTURE2D_DESC));
		rtDesc.ArraySize	= 1;
		rtDesc.Usage		= D3D11_USAGE_DEFAULT;
		rtDesc.Format		= FormatEngineToD3D(desc.nFormat);
		rtDesc.Width		= pRT->GetRealWidth();
		rtDesc.Height		= pRT->GetRealHeight();
		rtDesc.MipLevels	= 1;
		rtDesc.SampleDesc.Count = 1;
		rtDesc.BindFlags	= D3D11_BIND_SHADER_RESOURCE;
		if (desc.nUsage == Surface::USAGE_RENDERTARGET)
		{
			rtDesc.BindFlags |= D3D11_BIND_RENDER_TARGET;
		}
		else if (desc.nUsage == Surface::USAGE_DEPTHSTENCIL)
		{
			rtDesc.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
			if (desc.nFormat == Surface::FMT_D16)
			{
				rtDesc.Format = DXGI_FORMAT_R16_TYPELESS;
			}
		}

		HRESULT hr = S_OK;

		ID3D11Texture2D* pD3DTex = nullptr;
		hr = D3D11Device->CreateTexture2D( &rtDesc, nullptr, &pD3DTex);
		if (FAILED(hr))
		{
			GLog->Error("CreateRenderTarget failed!");
			return nullptr;
		}

		ULONG refCnt = pD3DTex->AddRef();
		refCnt = pD3DTex->Release();

		DXGI_FORMAT fmt = rtDesc.Format;
		if (desc.nFormat == Surface::FMT_D16)
		{
			fmt = DXGI_FORMAT_R16_UNORM;
		}

		// Create the shader resource view
		D3D11_SHADER_RESOURCE_VIEW_DESC DescRV;
		DescRV.Format = fmt;
		DescRV.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		DescRV.Texture2D.MipLevels = 1;
		DescRV.Texture2D.MostDetailedMip = 0;
		ID3D11ShaderResourceView* pShaderResourceView = nullptr;

		hr = D3D11Device->CreateShaderResourceView(pD3DTex, &DescRV, &pShaderResourceView);
		if (FAILED(hr))
		{
			GLog->Error("CreateRenderTarget failed!");
			return nullptr;
		}

		refCnt = pD3DTex->AddRef();
		refCnt = pD3DTex->Release();

		pRT->HALHandle = pShaderResourceView;


		Dx11TextureBind* pBind = new Dx11TextureBind;
		pBind->pTexture = pD3DTex;

		if (desc.nUsage == Surface::USAGE_RENDERTARGET)
		{
			// Create the render target view
			ID3D11RenderTargetView* pRTView = nullptr;
			D3D11_RENDER_TARGET_VIEW_DESC DescRT;
			DescRT.Format = fmt;
			DescRT.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			DescRT.Texture2D.MipSlice = 0;
			hr = D3D11Device->CreateRenderTargetView(pD3DTex, &DescRT, &pRTView);

			if (FAILED(hr))
			{
				GLog->Error("CreateRenderTarget failed!");
				return nullptr;
			}

			pBind->pRTView = pRTView;
		}
		else if (desc.nUsage == Surface::USAGE_DEPTHSTENCIL)
		{
			if (desc.nFormat == Surface::FMT_D16)
			{
				fmt = DXGI_FORMAT_D16_UNORM;
			}
			ID3D11DepthStencilView* pDSView = nullptr;
			D3D11_DEPTH_STENCIL_VIEW_DESC DescRT;
			DescRT.Format = fmt;
			DescRT.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
			DescRT.Texture2D.MipSlice = 0;
			hr = D3D11Device->CreateDepthStencilView(pD3DTex, &DescRT, &pDSView);

			if (FAILED(hr))
			{
				GLog->Error("CreateRenderTarget failed!");
				return nullptr;
			}

			pBind->pDSView = pDSView;
		}

		refCnt = pD3DTex->AddRef();
		refCnt = pD3DTex->Release();

		pRT->HALHandleRT = pBind;

		return pRT;
	}

	

	struct GeometryBufferInfo
	{
		int32	Occupied = 0;
		int32	Size = 0;
		D3D11_USAGE Usage;
		UINT		BindFlags;

		ID3D11Buffer* d3dBuffer = nullptr;
	};


	static vector<GeometryBufferInfo> GeometryBufferInfos_;

	static void ReleaseGeometryBuffer(GeometryBufferInfo& buffer)
	{
		if (buffer.d3dBuffer)
			buffer.d3dBuffer->Release();
		buffer = {};
	}


	Handle RendererDx11::CreateVertexBufferHandle(const void* data, int32 size)
	{
		D3D11_BUFFER_DESC bufferDesc = { 0 };
		bufferDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		bufferDesc.MiscFlags = 0;
		bufferDesc.ByteWidth = size;

		D3D11_SUBRESOURCE_DATA initData;
		D3D11_SUBRESOURCE_DATA* initDataPtr = nullptr;

		if (data == nullptr) {
			// dynamic buffer
			bufferDesc.Usage = D3D11_USAGE_DYNAMIC;
			bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		} else {
			bufferDesc.Usage = D3D11_USAGE_DEFAULT;
			bufferDesc.CPUAccessFlags = 0;

			initData.SysMemPitch = 0;
			initData.SysMemSlicePitch = 0;
			initData.pSysMem = data;

			initDataPtr = &initData;
		}

		ID3D11Buffer* d3dBuffer = nullptr;

		HRESULT hr = D3D11Device->CreateBuffer(&bufferDesc, initDataPtr, &d3dBuffer);
		if (FAILED(hr)) {
			GLog->Error("Create Vertex buffer failed hr = %#X", hr);
			return -1;
		}

		GeometryBufferInfo info = { 0 };
		info.Size = size;
		info.BindFlags = bufferDesc.BindFlags;
		info.Usage = bufferDesc.Usage;
		info.d3dBuffer = d3dBuffer;
		info.Occupied = 1;

		Handle slot = FindAvailableSlot(GeometryBufferInfos_);
		GeometryBufferInfos_[slot] = info;

		return slot;
	}


	Handle RendererDx11::CreateIndexBufferHandle(const void* data, int32 size)
	{
		D3D11_BUFFER_DESC bufferDesc = { 0 };
		bufferDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
		bufferDesc.MiscFlags = 0;
		bufferDesc.ByteWidth = size;

		D3D11_SUBRESOURCE_DATA initData;
		D3D11_SUBRESOURCE_DATA* initDataPtr = nullptr;

		if (data == nullptr) {
			// dynamic buffer
			bufferDesc.Usage = D3D11_USAGE_DYNAMIC;
			bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		}
		else {
			bufferDesc.Usage = D3D11_USAGE_DEFAULT;
			bufferDesc.CPUAccessFlags = 0;

			initData.SysMemPitch = 0;
			initData.SysMemSlicePitch = 0;
			initData.pSysMem = data;

			initDataPtr = &initData;
		}

		ID3D11Buffer* d3dBuffer = nullptr;

		HRESULT hr = D3D11Device->CreateBuffer(&bufferDesc, initDataPtr, &d3dBuffer);
		if (FAILED(hr)) {
			GLog->Error("Create index buffer failed hr = %#X", hr);
			return -1;
		}

		GeometryBufferInfo info = { 0 };
		info.Size = size;
		info.BindFlags = bufferDesc.BindFlags;
		info.Usage = bufferDesc.Usage;
		info.d3dBuffer = d3dBuffer;
		info.Occupied = 1;

		Handle slot = FindAvailableSlot(GeometryBufferInfos_);
		GeometryBufferInfos_[slot] = info;

		return slot;
	}
	
	
	std::unique_ptr<GPUBuffer> RendererDx11::CreateBuffer(const GPUBufferDesc& desc, const void* initialData)
	{
		if (!D3D11Device || desc.byteSize == 0 || desc.bindFlags == GPU_BUFFER_BIND_NONE)
			return {};

		const bool needsSrv = (desc.bindFlags & GPU_BUFFER_BIND_SHADER_RESOURCE) != 0;
		const bool needsUav = (desc.bindFlags & GPU_BUFFER_BIND_UNORDERED_ACCESS) != 0;
		if (needsUav && (D3D11Device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 || desc.usage != GPUBufferUsage::Default))
		{
			GLog->Error("DX11 UAV buffers require feature level 11.0+ and Default usage.");
			return {};
		}
		if (desc.usage == GPUBufferUsage::Immutable && !initialData)
			return {};
		if ((desc.bindFlags & GPU_BUFFER_BIND_CONSTANT) && (desc.byteSize % 16) != 0)
			return {};

		D3D11_BUFFER_DESC d3dDesc{};
		d3dDesc.ByteWidth = desc.byteSize;
		switch (desc.usage)
		{
		case GPUBufferUsage::Immutable:
			d3dDesc.Usage = D3D11_USAGE_IMMUTABLE;
			break;
		case GPUBufferUsage::Default:
			d3dDesc.Usage = D3D11_USAGE_DEFAULT;
			break;
		case GPUBufferUsage::Dynamic:
			d3dDesc.Usage = D3D11_USAGE_DYNAMIC;
			d3dDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			break;
		default:
			return {};
		}

		if (desc.bindFlags & GPU_BUFFER_BIND_VERTEX)
			d3dDesc.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
		if (desc.bindFlags & GPU_BUFFER_BIND_INDEX)
			d3dDesc.BindFlags |= D3D11_BIND_INDEX_BUFFER;
		if (desc.bindFlags & GPU_BUFFER_BIND_CONSTANT)
			d3dDesc.BindFlags |= D3D11_BIND_CONSTANT_BUFFER;
		if (needsSrv)
			d3dDesc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
		if (needsUav)
			d3dDesc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;

		switch (desc.viewType)
		{
		case GPUBufferViewType::None:
			if (needsSrv || needsUav)
				return {};
			break;
		case GPUBufferViewType::Structured:
			if (desc.elementStride == 0 || (desc.byteSize % desc.elementStride) != 0 ||
				(desc.bindFlags & (GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_INDEX | GPU_BUFFER_BIND_CONSTANT)) != 0)
				return {};
			d3dDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			d3dDesc.StructureByteStride = desc.elementStride;
			break;
		case GPUBufferViewType::Raw:
			if ((desc.byteSize % 4) != 0)
				return {};
			d3dDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
			break;
		default:
			return {};
		}

		D3D11_SUBRESOURCE_DATA initData{};
		initData.pSysMem = initialData;
		ComPtr<ID3D11Buffer> d3dBuffer;
		HRESULT hr = D3D11Device->CreateBuffer(&d3dDesc, initialData ? &initData : nullptr, d3dBuffer.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 CreateBuffer failed (size=%u, bind=0x%X): 0x%08lX", desc.byteSize, desc.bindFlags, hr);
			return {};
		}

		ComPtr<ID3D11ShaderResourceView> srv;
		if (needsSrv)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			if (desc.viewType == GPUBufferViewType::Structured)
			{
				srvDesc.Format = DXGI_FORMAT_UNKNOWN;
				srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
				srvDesc.Buffer.FirstElement = 0;
				srvDesc.Buffer.NumElements = desc.byteSize / desc.elementStride;
			}
			else
			{
				srvDesc.Format = DXGI_FORMAT_R32_TYPELESS;
				srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
				srvDesc.BufferEx.FirstElement = 0;
				srvDesc.BufferEx.NumElements = desc.byteSize / 4;
				srvDesc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
			}
			hr = D3D11Device->CreateShaderResourceView(d3dBuffer.Get(), &srvDesc, srv.GetAddressOf());
			if (FAILED(hr))
			{
				GLog->Error("DX11 CreateShaderResourceView for buffer failed: 0x%08lX", hr);
				return {};
			}
		}

		ComPtr<ID3D11UnorderedAccessView> uav;
		if (needsUav)
		{
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uavDesc.Buffer.FirstElement = 0;
			if (desc.viewType == GPUBufferViewType::Structured)
			{
				uavDesc.Format = DXGI_FORMAT_UNKNOWN;
				uavDesc.Buffer.NumElements = desc.byteSize / desc.elementStride;
				uavDesc.Buffer.Flags = 0;
			}
			else
			{
				uavDesc.Format = DXGI_FORMAT_R32_TYPELESS;
				uavDesc.Buffer.NumElements = desc.byteSize / 4;
				uavDesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
			}
			hr = D3D11Device->CreateUnorderedAccessView(d3dBuffer.Get(), &uavDesc, uav.GetAddressOf());
			if (FAILED(hr))
			{
				GLog->Error("DX11 CreateUnorderedAccessView for buffer failed: 0x%08lX", hr);
				return {};
			}
		}

		return std::make_unique<GPUBufferDX11>(desc, DeviceGeneration, std::move(d3dBuffer),
			std::move(srv), std::move(uav));
	}

	bool RendererDx11::UpdateBuffer(GPUBuffer& buffer, const void* data, size_t byteSize)
	{
		auto* dxBuffer = AsGPUBufferDX11(&buffer);
		if (!ImmediateContext || !dxBuffer || !dxBuffer->IsCurrentDevice() || !dxBuffer->Buffer() ||
			!data || byteSize != dxBuffer->GetDesc().byteSize)
			return false;

		if (dxBuffer->GetDesc().usage == GPUBufferUsage::Dynamic)
		{
			D3D11_MAPPED_SUBRESOURCE mapped{};
			const HRESULT hr = ImmediateContext->Map(dxBuffer->Buffer(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
			if (FAILED(hr))
			{
				GLog->Error("DX11 Map buffer failed: 0x%08lX", hr);
				return false;
			}
			std::memcpy(mapped.pData, data, byteSize);
			ImmediateContext->Unmap(dxBuffer->Buffer(), 0);
			return true;
		}
		if (dxBuffer->GetDesc().usage == GPUBufferUsage::Default)
		{
			ImmediateContext->UpdateSubresource(dxBuffer->Buffer(), 0, nullptr, data, 0, 0);
			return true;
		}
		return false;
	}

	bool RendererDx11::ReadBuffer(const GPUBuffer& buffer, void* destination, size_t byteSize)
	{
		const auto* dxBuffer = AsGPUBufferDX11(&buffer);
		if (!D3D11Device || !ImmediateContext || !dxBuffer || !dxBuffer->IsCurrentDevice() || !dxBuffer->Buffer() ||
			!destination || byteSize == 0 || byteSize > dxBuffer->GetDesc().byteSize)
			return false;

		D3D11_BUFFER_DESC stagingDesc{};
		stagingDesc.ByteWidth = dxBuffer->GetDesc().byteSize;
		stagingDesc.Usage = D3D11_USAGE_STAGING;
		stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Buffer> staging;
		HRESULT hr = D3D11Device->CreateBuffer(&stagingDesc, nullptr, staging.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 staging buffer creation failed: 0x%08lX", hr);
			return false;
		}

		ImmediateContext->CopyResource(staging.Get(), dxBuffer->Buffer());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		hr = ImmediateContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
		if (FAILED(hr))
		{
			GLog->Error("DX11 staging buffer Map failed: 0x%08lX", hr);
			return false;
		}
		std::memcpy(destination, mapped.pData, byteSize);
		ImmediateContext->Unmap(staging.Get(), 0);
		return true;
	}

	CGPUGeometryBuffer* RendererDx11::CreateGeometryBuffer(const CGeometry* geometry, CVertexFactory* vertexFactory)
	{
		return CreateGeometryBuffer(geometry, vertexFactory, GeometryBufferDesc{false, false}).release();
	}

	CGPUGeometryBuffer* CreateShaderGeometryDX11(const CGeometry* geometry, CVertexFactory* vertexFactory)
	{
		return static_cast<RendererDx11*>(GRenderDevice)->CreateGeometryBuffer(
			geometry, vertexFactory, GeometryBufferDesc{true, false}).release();
	}

	std::unique_ptr<CGPUGeometryBuffer> RendererDx11::CreateGeometryBuffer(const CGeometry* geometry,
		CVertexFactory* vertexFactory, const GeometryBufferDesc& desc)
	{
		if (!geometry || !vertexFactory)
			return {};

		auto buffer = std::make_unique<CGPUGeometryBufferDX11>();
		if (!desc.shaderManagedLayout)
		{
			buffer->mLayout = GetOrCreateVertexLayout(vertexFactory->mVertexLayouts);
			if (!buffer->mLayout)
				return {};
		}

		vector<int8> vertices;
		geometry->PrepareVertexData(vertices, vertexFactory->mVertexLayouts);
		if (vertices.empty() || vertices.size() > (std::numeric_limits<std::uint32_t>::max)())
			return {};

		GPUBufferDesc vertexDesc{};
		vertexDesc.byteSize = static_cast<std::uint32_t>(vertices.size());
		vertexDesc.usage = desc.writableVertices ? GPUBufferUsage::Default : GPUBufferUsage::Immutable;
		vertexDesc.bindFlags = GPU_BUFFER_BIND_VERTEX |
			(desc.writableVertices ? GPU_BUFFER_BIND_UNORDERED_ACCESS : GPU_BUFFER_BIND_NONE);
		vertexDesc.viewType = desc.writableVertices ? GPUBufferViewType::Raw : GPUBufferViewType::None;
		auto vertexBuffer = CreateBuffer(vertexDesc, vertices.data());
		if (!vertexBuffer)
			return {};
		buffer->mVertexBuffer.reset(static_cast<GPUBufferDX11*>(vertexBuffer.release()));

		vector<int8> indices;
		geometry->PrepareIndexData(indices);
		if (!indices.empty())
		{
			if (indices.size() > (std::numeric_limits<std::uint32_t>::max)())
				return {};
			GPUBufferDesc indexDesc{};
			indexDesc.byteSize = static_cast<std::uint32_t>(indices.size());
			indexDesc.usage = GPUBufferUsage::Immutable;
			indexDesc.bindFlags = GPU_BUFFER_BIND_INDEX;
			auto indexBuffer = CreateBuffer(indexDesc, indices.data());
			if (!indexBuffer)
				return {};
			buffer->mIndexBuffer.reset(static_cast<GPUBufferDX11*>(indexBuffer.release()));
		}
		return buffer;
	}

	GPUShaderParameterBuffer* RendererDx11::CreateShaderParameterBuffer(CShaderParameterBuffer* InBuffer)
	{
		stringstream stream;

		const string& BufferName = InBuffer->mName;
		
		stream << "cbuffer " << BufferName << " \n{\n";
		stream << GenerateParameterHLSLCode(InBuffer->mParameterBindings);;
		stream << "};\n";
		
		const String HLSLCode = stream.str();

		stream << " \
		float4 Main(float4 pos : POSITION) : SV_POSITION		\
		{														\
			return pos + mViewMatrix[0];						\
		}														\
		";

		// GLog->Info("CreateShaderParameterBuffer : ");
		// GLog->Info("%s", stream.str().c_str());

		const string ShaderName = "DummyShaderToCreateBuffer";
		ShaderCode code;
		code.name = ShaderName;
		code.text = stream.str();
		code.type = BaseShader::VERTEX_SHADER;

		std::unique_ptr<GPUShaderObjectDX11> shader(AsDX11Type(CreateGPUShaderObject(code, nullptr)));
		if (!shader)
			return nullptr;

		GPUShaderParameterBufferDX11* GPUShaderParameterBuffer = CollectShaderParameters(shader->Reflector, BufferName, InBuffer);
		if (GPUShaderParameterBuffer)
			GPUShaderParameterBuffer->HLSLCode = HLSLCode;
		
		return GPUShaderParameterBuffer;
	}


	void RendererDx11::UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData)
	{
		GPUShaderParameterBufferDX11* ParameterBufferDX11 = static_cast<GPUShaderParameterBufferDX11*>(InBuffer);
		
		ID3D11Buffer* D3D11Buffer = ParameterBufferDX11->D3DBuffer;
		
		D3D11_MAPPED_SUBRESOURCE res = { 0 };

		HRESULT hr = ImmediateContext->Map(
			D3D11Buffer,  0,
			D3D11_MAP_WRITE_DISCARD, 0, &res);

		if (FAILED(hr)) {
			GLog->Error("map shader parameter buffer failed. name : %s", ParameterBufferDX11->Name.c_str());
			return;
		}
		
		memcpy((int8*)res.pData, InData.data(), InData.size());

		ImmediateContext->Unmap(D3D11Buffer, 0);
	}
	

	ResourceBufferMapper::ResourceBufferMapper(Handle handle)
	{
		handle_ = handle;
		auto buffer = GeometryBufferInfos_[handle_];

		if (buffer.Usage != D3D11_USAGE_DYNAMIC) {
			GLog->Error("try to map non dynamic buffer!");
		}
		else {
			D3D11_MAPPED_SUBRESOURCE resource = { 0 };
			HRESULT hr = ImmediateContext->Map(buffer.d3dBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &resource);
			if (FAILED(hr)) {
				GLog->Error("map buffer resource  failed! hr = %#X", hr);
			}
			else {
				pointer = resource.pData;
			}
		}

	}

	ResourceBufferMapper::~ResourceBufferMapper()
	{
		if (pointer != nullptr) {
			auto buffer = GeometryBufferInfos_[handle_];
			ImmediateContext->Unmap(buffer.d3dBuffer, 0);
		}
	}

	void* ResourceBufferMapper::Ptr()
	{
		return pointer;
	}



	//////////////////////////////////////////////////////////////////////////


	void RendererDx11::Clear(int clearMask, const Color& clearColor, float fDepth , uint8 nStencil)
	{
		if (clearMask & IRenderDevice::CLEAR_FRAME_BUFFER)
		{
			for (int i = 0; i < 4; i++)
			{
				if (GDeviceState.rts[i])
					ImmediateContext->ClearRenderTargetView(GDeviceState.rts[i], clearColor.Ptr());
			}
		}

		UINT nFlag = 0;
		if (clearMask & IRenderDevice::CLEAR_DEPTH_BUFFER)
		{
			nFlag |= D3D10_CLEAR_DEPTH;
		}

		if (clearMask & IRenderDevice::CLEAR_STENCIL_BUFFER)
		{
			nFlag |= D3D10_CLEAR_STENCIL;
		}

		if (nFlag != 0)
		{
			if (GDeviceState.ds)
				ImmediateContext->ClearDepthStencilView(GDeviceState.ds, nFlag, fDepth, nStencil);
		}
	}
	
	bool RendererDx11::Present()
	{
		const HRESULT hr = SwapChain->Present(1, 0);
		if (FAILED(hr))
		{
			GLog->Error("DX11 Present failed: 0x%08lX (device status 0x%08lX)", hr, D3D11Device->GetDeviceRemovedReason());
			return false;
		}
		return true;
	}

	bool RendererDx11::ResizeFrameBuffer(uint width, uint height)
	{
		if (width == 0 || height == 0 || (width == FrameBufferWidth && height == FrameBufferHeight))
			return true;

		ReleaseFrameBuffer();
		const HRESULT hr = SwapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
		if (FAILED(hr))
		{
			GLog->Error("DX11 ResizeBuffers failed for %ux%u: 0x%08lX", width, height, hr);
			return false;
		}
		return CreateFrameBuffer(width, height);
	}

	bool ReadDx11Frame(Dx11Frame& frame)
	{
		if (!SwapChain)
			return false;

		ComPtr<ID3D11Texture2D> backBuffer;
		HRESULT hr = SwapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()));
		if (FAILED(hr))
		{
			GLog->Error("DX11 capture GetBuffer failed: 0x%08lX", hr);
			return false;
		}

		D3D11_TEXTURE2D_DESC desc{};
		backBuffer->GetDesc(&desc);
		if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.SampleDesc.Count != 1)
		{
			GLog->Error("DX11 capture requires a single-sample RGBA8 back buffer.");
			return false;
		}

		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		desc.MiscFlags = 0;
		ComPtr<ID3D11Texture2D> staging;
		hr = D3D11Device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 capture staging texture failed: 0x%08lX", hr);
			return false;
		}

		Dx11Frame captured;
		captured.width = desc.Width;
		captured.height = desc.Height;
		const size_t rowBytes = static_cast<size_t>(desc.Width) * 4;
		captured.rgba.resize(rowBytes * desc.Height);
		ImmediateContext->CopyResource(staging.Get(), backBuffer.Get());

		D3D11_MAPPED_SUBRESOURCE mapped{};
		hr = ImmediateContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
		if (FAILED(hr))
		{
			GLog->Error("DX11 capture Map failed: 0x%08lX", hr);
			return false;
		}
		const auto* source = static_cast<const uint8*>(mapped.pData);
		for (uint y = 0; y < desc.Height; ++y)
			std::memcpy(captured.rgba.data() + y * rowBytes, source + y * mapped.RowPitch, rowBytes);
		ImmediateContext->Unmap(staging.Get(), 0);

		frame = std::move(captured);
		return true;
	}

	RenderTarget* RendererDx11::GetFrameBuffer()
	{
		return nullptr;
	}

	RenderTarget* RendererDx11::GetDepthStencil()
	{
		return nullptr;
	}

	void RendererDx11::SetRenderTarget(uint idx, RenderTarget* pRenderTarget)
	{

	}

	void RendererDx11::SetDepthStencil(RenderTarget* pDepthStencil)
	{

	}

	void RendererDx11::SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil)
	{
		ID3D11RenderTargetView * pRTs[] = {nullptr, nullptr, nullptr, nullptr};

		for (uint i = 0; i < nRTs; i++)
		{
			if (pRenderTargets[i])
			{
				auto* pBind = static_cast<Dx11TextureBind*>(pRenderTargets[i]->HALHandleRT);
				pRTs[i] = pBind->pRTView;
			}
		}

		ID3D11DepthStencilView* pDSView = nullptr;
		if (pDepthStencil)
		{
			auto* pDSBind = static_cast<Dx11TextureBind*>(pDepthStencil->HALHandleRT);
			pDSView = pDSBind->pDSView;
		}

		ImmediateContext->OMSetRenderTargets(nRTs, pRTs, pDSView);
		GDeviceState.rts[0] = pRTs[0];
		GDeviceState.rts[1] = pRTs[1];
		GDeviceState.rts[2] = pRTs[2];
		GDeviceState.rts[3] = pRTs[3];
		GDeviceState.ds = pDSView;

	}

	void RendererDx11::GetFrameBufferSize(uint& nWidth, uint& nHeight)
	{
		nWidth = FrameBufferWidth;
		nHeight = FrameBufferHeight;
	}


	static ID3DBlob* CreateShaderSignature(const char* vsin)
	{
		//"float4 pos		: POSITION;"
		//"float3 normal	: NORMAL;"
		//"float2 tex		: TEXCOORD0;"

		const char* pCode =	\
			"struct VSIn"
			"{"
			"%s"
			"};"
			"float4 Main(VSIn vsin) : SV_POSITION"
			"{"
			"return float4(0, 0, 0, 0);"
			"}";

		char buffer[512];
		sprintf_s(buffer, sizeof(buffer), pCode, vsin);

		ID3D10Blob* pShader = nullptr;
		ID3D10Blob* pError = nullptr;


		HRESULT hr = S_FALSE;

		hr = D3DCompile(buffer, strlen(buffer), "CreateShaderSignature shader", nullptr, nullptr, "Main",
			"vs_4_0", 0, 0, &pShader, &pError);
		
		if (FAILED(hr)) {
			int code = HRESULT_CODE(hr);
			if (pError) {
				string errorMsg = static_cast<const char*>(pError->GetBufferPointer());
				pError->Release();
				GLog->Error("CreateShaderSignature error : %s", errorMsg.c_str());
			}
			return nullptr;
		}

		ID3DBlob* pInputSig = nullptr;
		hr = D3DGetInputSignatureBlob(pShader->GetBufferPointer(), pShader->GetBufferSize(), &pInputSig);
		assert(SUCCEEDED(hr));

		hr = pShader->Release();
		assert(SUCCEEDED(hr));

		return pInputSig;
	}




	const char* MapDX11SemanticName(Vertex::ElemUsage usage) {

		switch (usage)
		{
		case Aurora::Vertex::USAGE_POSITION:
			return "SV_Position";
		case Aurora::Vertex::USAGE_NORMAL:
			return "NORMAL";
		case Aurora::Vertex::USAGE_COLOR:
			return "COLOR";
		case Aurora::Vertex::USAGE_TEXCOORD:
			return "TEXCOORD";
		case Aurora::Vertex::USAGE_TANGENT:
			return "TANGENT";
		case Aurora::Vertex::USAGE_BINORMAL:
			return "BINORMAL";
		case Aurora::Vertex::USAGE_BLENDINDEX:
			return "BLENDINDICES";
		case Aurora::Vertex::USAGE_BLENDWEIGHT:
			return "BLENDWEIGHT";
		case Aurora::Vertex::USAGE_INDEX:
			assert(0);
			return "";
		default:
			assert(0);
			return "";
		}
	}


	DXGI_FORMAT MapDX11VertexElemType(Vertex::ElemType type)
	{
		switch (type)
		{
		case Aurora::Vertex::TYPE_FLOAT:
			return DXGI_FORMAT_R32_FLOAT;

		case Aurora::Vertex::TYPE_FLOAT2:
			return DXGI_FORMAT_R32G32_FLOAT;

		case Aurora::Vertex::TYPE_FLOAT3:
			return DXGI_FORMAT_R32G32B32_FLOAT;

		case Aurora::Vertex::TYPE_FLOAT4:
			return DXGI_FORMAT_R32G32B32A32_FLOAT;

		case Aurora::Vertex::TYPE_UBYTE4_UINT:
			return DXGI_FORMAT_R8G8B8A8_UINT;

		case Aurora::Vertex::TYPE_UBYTE4_UNORM:
			return DXGI_FORMAT_R8G8B8A8_UNORM;

		case Aurora::Vertex::TYPE_USHORT_UINT:
			return DXGI_FORMAT_R16_UINT;

		case Aurora::Vertex::TYPE_UINT:
			return DXGI_FORMAT_R32_UINT;
		default:
			assert(0);
			return DXGI_FORMAT_R32G32B32_FLOAT;
		}
	}


	const char* MapVertexElementDeclaration(Vertex::ElemUsage usage)
	{
		switch (usage)
		{
		case Aurora::Vertex::USAGE_POSITION:
			return "float4 Position";

		case Aurora::Vertex::USAGE_NORMAL:
			return "float3 Normal";

		case Aurora::Vertex::USAGE_COLOR:
			return "float4 Color";

		case Aurora::Vertex::USAGE_TEXCOORD:
			return "float2 Texcoord";

		case Aurora::Vertex::USAGE_TANGENT:
			return "float4 Tangent";

		case Aurora::Vertex::USAGE_BINORMAL:
			return "float3 Binormal";

		case Aurora::Vertex::USAGE_BLENDINDEX:
			return "float4 BlendIndex";

		case Aurora::Vertex::USAGE_BLENDWEIGHT:
			return "float4 BlendWeight";

		case Aurora::Vertex::USAGE_INDEX:
			assert(0);
			return "";

		default:
			assert(0);
			return "";
		}

	}



	static ComPtr<ID3DBlob> CreateSignatureWithVertexLayout(const vector<VertexLayoutItem>& layoutItems)
	{

		string vsInputCode = "struct GeomVertexInput {\n";
		char line[256] = { 0 };

		for (auto item = layoutItems.begin(); item != layoutItems.end(); ++item) {

			const char* decl = MapVertexElementDeclaration((Vertex::ElemUsage)item->usage);
			const char* semanticName = MapDX11SemanticName((Vertex::ElemUsage)item->usage);
			
			char buff[8];
			auto indexName = (item->usageIndex > 0) ? itoa(item->usageIndex, buff, 10) : "";
			sprintf(line, "%s%s : %s%s;\n", decl, indexName, semanticName, indexName);
			vsInputCode += line;
		}

		vsInputCode += "};\n";

		string signatureCode = vsInputCode;
			   
		signatureCode += "\
			float4 Main(GeomVertexInput vsin) : SV_POSITION	 \
			{										 \
			return float4(0, 0, 0, 0);				 \
			};										 \
		";


		ComPtr<ID3DBlob> shader;
		ComPtr<ID3DBlob> errors;
		const HRESULT hr = D3DCompile(signatureCode.data(), signatureCode.size(), "DX11 input layout",
			nullptr, nullptr, "Main", "vs_4_0", 0, 0, shader.GetAddressOf(), errors.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 input layout signature compilation failed: 0x%08lX", hr);
			if (errors)
				GLog->Error("%s", static_cast<const char*>(errors->GetBufferPointer()));
			return {};
		}
		return shader;
	}

	struct VertexLayoutInfo
	{
		vector<VertexLayoutItem> items;
		ComPtr<ID3D11InputLayout> layout;
		vector<uint8_t> signature;
	};

	static vector<VertexLayoutInfo> VertexLayouts_;

	ID3D11InputLayout* RendererDx11::GetOrCreateVertexLayout(const vector<VertexLayoutItem>& items,
		const vector<uint8_t>* bytecode)
	{
		for (const auto& cached : VertexLayouts_)
		{
			if ((bytecode ? cached.signature == *bytecode : cached.signature.empty()) &&
				std::equal(cached.items.begin(), cached.items.end(), items.begin(), items.end(),
				[](const VertexLayoutItem& a, const VertexLayoutItem& b)
				{
					return a.type == b.type && a.usage == b.usage && a.usageIndex == b.usageIndex;
				}))
				return cached.layout.Get();
		}

		vector<D3D11_INPUT_ELEMENT_DESC> elements;
		for (const auto& item : items)
		{
			D3D11_INPUT_ELEMENT_DESC desc{};
			desc.SemanticName = bytecode && item.usage == Vertex::USAGE_POSITION
				? "POSITION" : MapDX11SemanticName(static_cast<Vertex::ElemUsage>(item.usage));
			desc.SemanticIndex = item.usageIndex;
			desc.Format = MapDX11VertexElemType(static_cast<Vertex::ElemType>(item.type));
			desc.AlignedByteOffset = D3D11_APPEND_ALIGNED_ELEMENT;
			desc.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
			elements.push_back(desc);
		}

		auto signature = bytecode ? ComPtr<ID3DBlob>{} : CreateSignatureWithVertexLayout(items);
		if (!bytecode && !signature)
			return nullptr;

		ComPtr<ID3D11InputLayout> layout;
		const HRESULT hr = D3D11Device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()),
			bytecode ? bytecode->data() : signature->GetBufferPointer(),
			bytecode ? bytecode->size() : signature->GetBufferSize(), layout.GetAddressOf());
		if (FAILED(hr))
		{
			GLog->Error("DX11 CreateInputLayout failed: 0x%08lX", hr);
			return nullptr;
		}

		VertexLayouts_.push_back({items, std::move(layout), bytecode ? *bytecode : vector<uint8_t>{}});
		return VertexLayouts_.back().layout.Get();
	}

	void RendererDx11::ExecuteOperator(const RenderOperator& op)
	{
		ExecuteOperator(op, AsDX11Type(op.GeometryBuffer)->mLayout.Get());
	}

	bool ExecuteShaderDrawDX11(const RenderOperator& op, const std::vector<uint8_t>& bytecode)
	{
		auto* renderer = static_cast<RendererDx11*>(GRenderDevice);
		auto* layout = renderer->GetOrCreateVertexLayout(op.mVertexFactory->mVertexLayouts, &bytecode);
		if (!layout)
			return false;
		renderer->ExecuteOperator(op, layout);
		return true;
	}

	bool PrepareShaderLayoutDX11(const CVertexFactory& factory, const std::vector<uint8_t>& bytecode)
	{
		return static_cast<RendererDx11*>(GRenderDevice)->GetOrCreateVertexLayout(factory.mVertexLayouts, &bytecode) != nullptr;
	}

	void RendererDx11::ExecuteOperator(const RenderOperator& op, ID3D11InputLayout* layout)
	{
		const auto* buffer = AsDX11Type(op.GeometryBuffer);
		if (!buffer || !buffer->mVertexBuffer || !buffer->mVertexBuffer->IsCurrentDevice())
			return;
		ID3D11Buffer* vertex = buffer->mVertexBuffer->Buffer();
		const UINT stride = op.mVertexFactory->GetStride();
		const UINT offset = 0;

		ImmediateContext->IASetPrimitiveTopology(D3D11Mapping::PrimitiveTopology(op.PrimType));
		ImmediateContext->IASetVertexBuffers(0, 1, &vertex, &stride, &offset);
		ImmediateContext->IASetInputLayout(layout);
		if (buffer->mIndexBuffer)
		{
			if (!buffer->mIndexBuffer->IsCurrentDevice())
				return;
			ID3D11Buffer* index = buffer->mIndexBuffer->Buffer();
			ImmediateContext->IASetIndexBuffer(index, DXGI_FORMAT_R32_UINT, 0);
			ImmediateContext->DrawIndexed(op.IndexCount, op.StartIndex, op.BaseVertexIndex);
		}
		else
		{
			ImmediateContext->Draw(op.IndexCount, op.BaseVertexIndex);
		}
	}

	void RendererDx11::Shutdown()
	{
		if (!D3D11Device)
			return;

		ImmediateContext->ClearState();
		samplerStates_.clear();
		rasterizerStates_.clear();
		ReleaseFrameBuffer();
		VertexLayouts_.clear();
		for (auto& buffer : GeometryBufferInfos_)
			ReleaseGeometryBuffer(buffer);
		GeometryBufferInfos_.clear();
		++DeviceGeneration;

		SwapChain->Release();
		SwapChain = nullptr;
		ImmediateContext->Flush();
		ImmediateContext->Release();
		ImmediateContext = nullptr;

#ifdef _DEBUG
		ComPtr<ID3D11Debug> debug;
		if (SUCCEEDED(D3D11Device->QueryInterface(IID_PPV_ARGS(debug.GetAddressOf()))))
		{
			debug->ReportLiveDeviceObjects(static_cast<D3D11_RLDO_FLAGS>(D3D11_RLDO_DETAIL | D3D11_RLDO_IGNORE_INTERNAL));
		}
#endif
		D3D11Device->Release();
		D3D11Device = nullptr;
	}

	D3D11_BLEND MapBlendFactor(BlendFactor factor)
	{
		static D3D11_BLEND table[] = { D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR,
			D3D11_BLEND_INV_SRC_COLOR,D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR,
			D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
			D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_INV_BLEND_FACTOR };

		return table[(int)factor];
	}


	D3D11_BLEND_OP MapBlendOp(BlendOp op)
	{
		static D3D11_BLEND_OP table[] = { D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_SUBTRACT,
			D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_MIN, D3D11_BLEND_OP_MAX };

		return table[(int)op];
	}


	D3D11_CULL_MODE MapCullMode(CullMode mode)
	{
		static D3D11_CULL_MODE table[] = { D3D11_CULL_FRONT, D3D11_CULL_BACK, D3D11_CULL_NONE };
		return table[(int)mode];
	}


	D3D11_COMPARISON_FUNC MapCmpFunc(CompareFunc fuc)
	{
		static D3D11_COMPARISON_FUNC table[] = { D3D11_COMPARISON_NEVER,
			D3D11_COMPARISON_EQUAL, D3D11_COMPARISON_NOT_EQUAL, D3D11_COMPARISON_LESS,
			D3D11_COMPARISON_LESS_EQUAL, D3D11_COMPARISON_GREATER,
			D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_ALWAYS };
		return table[(int)fuc];
	}

	D3D11_FILL_MODE MapFillMode(FillMode mode)
	{
		static D3D11_FILL_MODE table[] = { D3D11_FILL_WIREFRAME, D3D11_FILL_SOLID };
		return table[(int)mode];
	}


	D3D11_STENCIL_OP MapStencilOp(StencilOp op)
	{
		static D3D11_STENCIL_OP table[] = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_ZERO,
			D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_INCR_SAT, D3D11_STENCIL_OP_DECR_SAT,
			D3D11_STENCIL_OP_INVERT, D3D11_STENCIL_OP_INCR, D3D11_STENCIL_OP_DECR };

		return table[(int)op];
	}


	enum class RenderStateFlag : uint8
	{
		BLEND = 0x1,
		DEPTH_STENCIL = 0x2,
		RASTERIZER = 0x4
	};

	class RenderStateObjectDx11 : public RenderStateObject
	{
	public:
		int32	Flag = 0;
		ComPtr<ID3D11BlendState> BlendState;
		ComPtr<ID3D11RasterizerState> RasterizerState;
	};

	
	RenderStateObject*	RendererDx11::CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode,
		FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable)
	{
		D3D11_RASTERIZER_DESC desc = { 0 };
		desc.FillMode	= MapFillMode(fillMode);
		desc.CullMode = MapCullMode(cullMode);
		desc.FrontCounterClockwise = (BOOL)FrontCounterClockwise;
		desc.DepthBias = DepthBias;
		desc.DepthBiasClamp		= 0.0f;
		desc.SlopeScaledDepthBias = SlopeScaledDepthBias * 0.001f;
		desc.DepthClipEnable	= TRUE;
		desc.ScissorEnable		= FALSE;
		desc.MultisampleEnable	= FALSE;
		desc.AntialiasedLineEnable = (BOOL)AntialiasedLineEnable;

		ComPtr<ID3D11RasterizerState> rasterizerState;
		if (FAILED(D3D11Device->CreateRasterizerState(&desc, rasterizerState.GetAddressOf()))) {
			GLog->Error("create d3d11 Rasterizer state object failed!");
			return nullptr;
		}

		auto obj = std::make_unique<RenderStateObjectDx11>();
		obj->Flag = (int)RenderStateFlag::RASTERIZER;
		obj->RasterizerState = std::move(rasterizerState);

		return obj.release();
	}

	void RendererDx11::BindRasterizerState(RenderStateObject* handle)
	{
		RenderStateObjectDx11* obj = (RenderStateObjectDx11*)handle;
		assert(obj->Flag == (int)RenderStateFlag::RASTERIZER);
		ImmediateContext->RSSetState(obj->RasterizerState.Get());
	}

	bool RendererDx11::SetRasterizerState(const RasterizerDesc& desc)
	{
		const auto cached = std::find_if(rasterizerStates_.begin(), rasterizerStates_.end(),
			[&](const auto& item) { return item.first == desc; });
		if (cached != rasterizerStates_.end())
		{
			BindRasterizerState(cached->second.get());
			return true;
		}

		std::unique_ptr<RenderStateObject> state(CreateRasterizerState(desc.frontCounterClockwise,
			desc.cullMode, desc.fillMode, desc.depthBias, desc.slopeScaledDepthBias, desc.antialiasedLine));
		if (!state)
			return false;
		rasterizerStates_.emplace_back(desc, std::move(state));
		BindRasterizerState(rasterizerStates_.back().second.get());
		return true;
	}

	RenderStateObject*	RendererDx11::CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend,
	                                                   BlendOp  op, uint8 WriteMask, bool AlphaToCoverageEnable)
	{
		D3D11_BLEND_DESC desc = { 0 };
		desc.AlphaToCoverageEnable		= AlphaToCoverageEnable;
		desc.IndependentBlendEnable		= FALSE;
		desc.RenderTarget[0].BlendEnable	= (BOOL)BlendEnable;
		desc.RenderTarget[0].SrcBlend		= MapBlendFactor(SrcBlend);
		desc.RenderTarget[0].DestBlend		= MapBlendFactor(DestBlend);
		desc.RenderTarget[0].BlendOp		= MapBlendOp(op);

		// ��ʱ��֧��alphaͨ��������Ϸ�ʽ
		desc.RenderTarget[0].SrcBlendAlpha	= MapBlendFactor(SrcBlend);
		desc.RenderTarget[0].DestBlendAlpha	= MapBlendFactor(DestBlend);
		desc.RenderTarget[0].BlendOpAlpha	= MapBlendOp(op);
		desc.RenderTarget[0].RenderTargetWriteMask = WriteMask & D3D11_COLOR_WRITE_ENABLE_ALL;

		ID3D11BlendState* blendState = nullptr;
		if (FAILED(D3D11Device->CreateBlendState(&desc, &blendState))) {
			GLog->Error("create d3d11 blend state object failed!");
			return nullptr;
		}

		RenderStateObjectDx11* obj = new RenderStateObjectDx11();
		obj->Flag = (int)RenderStateFlag::BLEND;
		obj->BlendState.Attach(blendState);

		return obj;
	}


	void RendererDx11::BindBlendState(RenderStateObject* handle, const Color& BlendFactor)
	{
		RenderStateObjectDx11* obj = (RenderStateObjectDx11*)handle;
		assert(obj->Flag == (int)RenderStateFlag::BLEND);
		ImmediateContext->OMSetBlendState(obj->BlendState.Get(), BlendFactor.Ptr(), 0xffffffff);
	}



}
