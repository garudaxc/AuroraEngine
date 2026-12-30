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
		DestAlpha,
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
		uint8 maxAnisotropy = 1;

		bool operator==(const SamplerDesc& other) const
		{
			return filter == other.filter && addressU == other.addressU &&
				addressV == other.addressV && addressW == other.addressW &&
				maxAnisotropy == other.maxAnisotropy;
		}
	};

	enum class CompareFunc : uint8
	{
		Never = 0,
		Equal,
		NotEqual,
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

	enum class ShaderStage : uint8
	{
		Vertex = 0,
		Pixel,
		Compute,
	};

	struct DepthStencilDesc
	{
		bool depthEnable = true;
		bool depthWrite = true;
		CompareFunc depthFunc = CompareFunc::Less;
		bool stencilEnable = false;

		bool operator==(const DepthStencilDesc& other) const
		{
			return depthEnable == other.depthEnable && depthWrite == other.depthWrite &&
				depthFunc == other.depthFunc && stencilEnable == other.stencilEnable;
		}
	};

	struct BlendDesc
	{
		bool blendEnable = false;
		BlendFactor srcBlend = BlendFactor::One;
		BlendFactor destBlend = BlendFactor::Zero;
		BlendOp blendOp = BlendOp::Add;
		uint8 writeMask = 0x0F;
		bool alphaToCoverage = false;

		bool operator==(const BlendDesc& other) const
		{
			return blendEnable == other.blendEnable && srcBlend == other.srcBlend &&
				destBlend == other.destBlend && blendOp == other.blendOp &&
				writeMask == other.writeMask && alphaToCoverage == other.alphaToCoverage;
		}
	};

	class RenderStateBase
	{
	public:
		RenderStateBase() = default;
		virtual ~RenderStateBase() = default;

		virtual void CreateDeviceObject() {}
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
