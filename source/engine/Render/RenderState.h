#pragma once
#include "Core/stdheader.h"

namespace Aurora
{

	class RenderStateObject;

	enum class BlendFactor : uint8
	{
		Zero = 0,
		One,
		SrcColor,
		InvSrcColor,
		DestColor,
		InvDestColor,
		SrcAlpha,
		InvSrcAlpha,
		DestAplha,
		InvDestAlpha,
		BlendFactor,
		InvBlendFactor,
	};


	enum class BlendOp : uint8
	{
		Add = 0,
		Subtract,
		RevSubtract,
		Min,
		Max,
	};

	enum class CullMode : uint8
	{
		Front = 0,
		Back,
		None,
	};

	enum class FillMode : uint8
	{
		WireFrame = 0,
		Solid,
	};

	struct RasterizerDesc
	{
		bool frontCounterClockwise = false;
		CullMode cullMode = CullMode::Back;
		FillMode fillMode = FillMode::Solid;
		int depthBias = 0;
		int slopeScaledDepthBias = 0;
		bool antialiasedLine = false;

		bool operator==(const RasterizerDesc& other) const
		{
			return frontCounterClockwise == other.frontCounterClockwise && cullMode == other.cullMode &&
				fillMode == other.fillMode && depthBias == other.depthBias &&
				slopeScaledDepthBias == other.slopeScaledDepthBias && antialiasedLine == other.antialiasedLine;
		}
	};

	enum class TextureFilter : uint8 { Point, Linear };
	enum class TextureAddress : uint8 { Wrap, Clamp };

	struct SamplerDesc
	{
		TextureFilter filter = TextureFilter::Linear;
		TextureAddress addressU = TextureAddress::Wrap;
		TextureAddress addressV = TextureAddress::Wrap;
		TextureAddress addressW = TextureAddress::Wrap;

		bool operator==(const SamplerDesc& other) const
		{
			return filter == other.filter && addressU == other.addressU &&
				addressV == other.addressV && addressW == other.addressW;
		}
	};

	enum class CompareFunc : uint8
	{
		Never = 0,
		Equal,
		NotEuqal,
		Less,
		LessEqual,
		Greater,
		GreaterEqual,
		Always,
	};



	enum class StencilOp : uint8
	{
		Keep = 0,
		Zero,
		Replace,
		IncrSat,
		DecrSat,
		Invert,
		Incr,
		Decr,
	};

//	
//
//
//
//
//	class DepthStencilStateOjbect : public RenderStateObject
//	{
//	public:
//		struct Desc
//		{
//			bool								DepthEable;
//			bool								DepthWriteEnable;
//			RenderStateObject::CompareFunc		DepthFunc;
//			bool								StencilEnable;
//			uint8								StencilReadMask;
//			uint8								StencilWriteMask;
//			RenderStateObject::StencilOp		StencilOpFrontFace;
//			RenderStateObject::StencilOp		StencilOpBackFace;
//
//
//			Desc() :DepthEable(true), DepthWriteEnable(true), DepthFunc(RenderStateObject::CompareLessEqual),
//				StencilEnable(false), StencilReadMask(0), StencilWriteMask(0),
//				StencilOpFrontFace(RenderStateObject::StencilOpZero), StencilOpBackFace(RenderStateObject::StencilOpZero) {}
//
//		};
//
//		Desc				desc;
//
//		//DepthStencilStateOjbect(const Desc& d):desc(d)	{}
//
//			/* BOOL DepthEnable;
//			D3D10_DEPTH_WRITE_MASK DepthWriteMask;
//			D3D10_COMPARISON_FUNC DepthFunc;
//			BOOL StencilEnable;
//			UINT8 StencilReadMask;
//			UINT8 StencilWriteMask;
//			D3D10_DEPTH_STENCILOP_DESC FrontFace;
//			D3D10_DEPTH_STENCILOP_DESC BackFace;*/
//
//	};
//
//
//	class RasterStateObject : public RenderStateObject
//	{
//	public:
//		struct Desc
//		{
//			RenderStateObject::FillMode			FillMode;
//			RenderStateObject::CullMode			CullMode;
//			bool								FrontClockwise;
//			int									DepthBias;
//			float								DepthBiasClamp;
//			float								Slope;
//			bool								ScissorEnable;
//			bool								MultisampleEnable;
//			bool								AntialiasedLineEable;
//
//			Desc() :FillMode(RenderStateObject::FillSolid), CullMode(RenderStateObject::CullBack),
//				FrontClockwise(false), DepthBias(0), DepthBiasClamp(0.0f), Slope(0.0f), ScissorEnable(false),
//				MultisampleEnable(false), AntialiasedLineEable(false) {}
//		};
//
//
//		Desc				desc;
//		/*D3D10_FILL_MODE FillMode;
//			D3D10_CULL_MODE CullMode;
//			BOOL FrontCounterClockwise;
//			INT DepthBias;
//			FLOAT DepthBiasClamp;
//			FLOAT SlopeScaledDepthBias;
//			BOOL DepthClipEnable;
//			BOOL ScissorEnable;
//			BOOL MultisampleEnable;
//			BOOL AntialiasedLineEnable;
//*/
//	};
//



//		};
//	};
//
//	class SamplerStateObject : public RenderStateObject
//	{
//	public:
//		struct Desc
//		{
//			/*D3D10_FILTER Filter;
//			D3D10_TEXTURE_ADDRESS_MODE AddressU;
//			D3D10_TEXTURE_ADDRESS_MODE AddressV;
//			D3D10_TEXTURE_ADDRESS_MODE AddressW;
//			FLOAT MipLODBias;
//			UINT MaxAnisotropy;
//			D3D10_COMPARISON_FUNC ComparisonFunc;
//			FLOAT BorderColor[4];
//			FLOAT MinLOD;
//			FLOAT MaxLOD;*/
//
//		};
//	};



	class RenderStateBase
	{
	public:
		RenderStateBase() {}
		~RenderStateBase()	{}

		virtual		void	CreateDeviceObject() {}


	private:

	};



	template<bool DepthEnable = true>
	class DepthStencilState : public RenderStateBase
	{
	public:
		bool	DepthEable_;
		bool	DepthWriteEnable_;

		
		DepthStencilState();

		virtual void	CreateDeviceObject();
	};











}
