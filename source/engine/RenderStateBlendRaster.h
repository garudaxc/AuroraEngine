#pragma once

// 仅由 Renderer.h 在 namespace Aurora 内、于 IRenderDevice 与 extern GRenderDevice 之后 include（模板需完整 IRenderDevice）。

	template<
		bool BlendEnable = false, BlendFactor SrcBlend = BlendFactor::One,
		BlendFactor DestBlend = BlendFactor::Zero, BlendOp Op = BlendOp::Add,
		uint8 WriteMask = 0xff, bool AlphaToCoverageEnable = false>
	class BlendState : public RenderStateBase
	{
	public:
		BlendState()
		{
		}

		virtual void CreateDeviceObject()
		{
			if (StaticHandle_ == nullptr)
			{
				handle_ = GRenderDevice->CreateBlendState(BlendEnable_, SrcBlend_, DestBlend_, BlendOp_, WriteMask_, AlphaToCoverageEnable_);
				StaticHandle_ = handle_;
			}
			else
			{
				handle_ = StaticHandle_;
			}
		}

		void BindToDevice()
		{
			if (handle_ != nullptr)
			{
				GRenderDevice->BindBlendState(handle_, Color::WHITE);
			}
		}

	private:
		bool BlendEnable_ = BlendEnable;
		BlendFactor SrcBlend_ = SrcBlend;
		BlendFactor DestBlend_ = DestBlend;
		BlendOp BlendOp_ = Op;
		uint8 WriteMask_ = WriteMask;
		bool AlphaToCoverageEnable_ = AlphaToCoverageEnable;

		static RenderStateObject* StaticHandle_;
		RenderStateObject* handle_ = nullptr;
	};

	template<bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend, BlendOp Op, uint8 WriteMask, bool AlphaToCoverageEnable>
	RenderStateObject* BlendState<BlendEnable, SrcBlend, DestBlend, Op, WriteMask, AlphaToCoverageEnable>::StaticHandle_ = nullptr;

	template <
		bool FrontCounterClockwise = false, CullMode cullMode = CullMode::Back,
		FillMode fillMode = FillMode::Solid, int DepthBias = 0, int SlopeScaledDepthBias = 0,
		bool AntialiasedLineEnable = false>
	class RasterizerState : public RenderStateBase
	{
	public:
		RasterizerState()
		{
		}

		virtual void CreateDeviceObject()
		{
			if (StaticHandle_ == nullptr)
			{
				handle_ = GRenderDevice->CreateRasterizerState(FrontCounterClockwise_, cullMode_, fillMode_, DepthBias_, SlopeScaledDepthBias_,
					AntialiasedLineEnable_);
				StaticHandle_ = handle_;
			}
			else
			{
				handle_ = StaticHandle_;
			}
		}

		void BindToDevice()
		{
			if (handle_ != nullptr)
			{
				GRenderDevice->BindRasterizerState(handle_);
			}
		}

	private:
		bool FrontCounterClockwise_ = FrontCounterClockwise;
		int SlopeScaledDepthBias_ = SlopeScaledDepthBias;
		bool AntialiasedLineEnable_ = AntialiasedLineEnable;
		CullMode cullMode_ = cullMode;
		FillMode fillMode_ = fillMode;
		int DepthBias_ = DepthBias;

		static RenderStateObject* StaticHandle_;
		RenderStateObject* handle_ = nullptr;
	};

	template <bool FrontCounterClockwise, CullMode cullMode, FillMode fillMode, int DepthBias, int SlopeScaledDepthBias,
		bool AntialiasedLineEnable>
	RenderStateObject* RasterizerState<FrontCounterClockwise, cullMode, fillMode, DepthBias, SlopeScaledDepthBias,
		AntialiasedLineEnable>::StaticHandle_ = nullptr;
