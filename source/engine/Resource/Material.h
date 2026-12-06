#pragma once
#include "Core/stdheader.h"
#include "Resource/ResourceManager.h"
#include "Resource/MaterialBase.h"

struct ID3D10Buffer;
struct ID3D10Effect;
struct ID3D10EffectVariable;
struct ID3D10EffectScalarVariable;
struct ID3D10EffectVectorVariable;
struct ID3D10EffectMatrixVariable;
struct ID3D10EffectShaderResourceVariable;

namespace Aurora
{

//////////////////////////////////////////////////////////////////////////

enum EShaderVarType
{
	SVT_SCALAR,
	SVT_VECTOR,
	SVT_MATRIX,
	SVT_TEXTURE,
	SVT_SAMPLER,
};

class ShaderVariable
{
public:


	ShaderVariable(const string& name);
	virtual ~ShaderVariable();

	const string&		GetName() const					{	return m_Name;	}
	uint				GetNumElement() const			{	return m_nNumElem;	}
	virtual EShaderVarType	GetType() const = 0;
	virtual void		SetValue(void* pData) = 0;

protected:
	string		m_Name;
	uint		m_nNumElem;
};

class ScalarShaderVariable : public ShaderVariable
{
public:
	ScalarShaderVariable(const string& name, ID3D10EffectVariable* pEffectVariable);
	~ScalarShaderVariable();
	virtual EShaderVarType	GetType() const;
	virtual void		SetValue(void* pData);

private:
	ID3D10EffectScalarVariable*		m_pD3DEffectVariable;

};

class VectorShaderVariable : public ShaderVariable
{
public:
	VectorShaderVariable(const string& name, uint numFloats, ID3D10EffectVariable* pEffectVariable);
	virtual ~VectorShaderVariable();

	virtual EShaderVarType	GetType() const;
	virtual void		SetValue(void* pData);

private:
	ID3D10EffectVectorVariable*		m_pD3DEffectVariable;
};

class MatrixShaderVariable : public ShaderVariable
{
public:
	MatrixShaderVariable(const string& name, uint nNumRows, uint nNumColumns, 
							ID3D10EffectVariable* pEffectVariable);
	virtual ~MatrixShaderVariable();

	virtual EShaderVarType	GetType() const;
	virtual void		SetValue(void* pData);

private:
	ID3D10EffectMatrixVariable*		m_pD3DEffectVariable;
	uint		m_nNumRows;
	uint		m_nNumColumns;

};

class TextureShaderVariable : public ShaderVariable
{
public:
	TextureShaderVariable(const string& name, ID3D10EffectVariable* pEffectVariable);
	virtual ~TextureShaderVariable();

	virtual EShaderVarType	GetType() const;
	virtual void		SetValue(void* pData);

private:
	ID3D10EffectShaderResourceVariable*		m_pD3DEffectVariable;
};


struct ConstBuffer
{
	string name;
	int size;
	int numMember;

	ID3D10Buffer* handle;
};



class MaterialTemplate
{
public:
	MaterialTemplate();
	~MaterialTemplate();

	bool	Load(const string& pathName, const set<string>& MaterialDef);

	ShaderVariable*	FindShaderVariable(const string& name);

	uint	GetNumShaderVariables() const		{	return m_Variables.size();	}
	ShaderVariable*	GetShaderVariable(uint idx)	{	return m_Variables[idx];	}

	void	Apply(uint nTechnique);

protected:
	void	InitShaderVariables();

	uint		m_nNumTechnique = 0;
	uint		m_nNumVariable = 0;

	int m_nConstBuffer = 0;


	ID3D10Effect*	m_pD3DEffect = nullptr;

	vector<ShaderVariable*>		m_Variables;

	vector<ConstBuffer> m_ConstBuffers;

};


//////////////////////////////////////////////////////////////////////////
enum EShaderVarible
{
	SV_MATVIEW = 0,
	SV_MATPROJ,
	SV_MATVIEWPROJ,

	SV_BACKBUFFERSIZE,
	SV_CAMERAVECX,
	SV_CAMERAVECY,
	SV_CAMERAVECZ,
	SV_CAMERAPARAM,
	SV_CAMERAPOS,
	SV_CAMERALOOKDIR,

	SV_GBUFFER0,
	SV_GBUFFER1,
	SV_LIGHTINGBUFFER,
	
	SV_NUMBER,
};


class ShaderManager : public MaterialTemplate
{
public:
	ShaderManager();
	~ShaderManager();

	void		Initialize();
	void		Finalize();

	void*		GetPoolHandle()			{	return m_PoolHandle;	}

	void SetVector(EShaderVarible sv, const float* v);

	void SetTexture(EShaderVarible sv, Texture* pTex);

	void SetMatrix(EShaderVarible sv, const Matrix4f& mat);

	void BindGPassShader();
	void BindDirLightShader();
	void BindShadingPassShader();
	void BindDebugShader();

	//void		SetViewProj(const Matrix4f& matViewProj);
private:

	
	VectorShaderVariable*		m_pVecCameraParam = nullptr;

	ShaderVariable* m_ShaderVars[SV_NUMBER] = {};

	void*		m_PoolHandle = nullptr;
};

extern ShaderManager GShaderManager;


//////////////////////////////////////////////////////////////////////////


class MaterialTemplateManager
{
public:
	MaterialTemplateManager();
	~MaterialTemplateManager();

	void Initialize();
	void Finalize();

	MaterialTemplate*	GetMaterialTemplate(const ResourceID& id, const set<string>& MaterialDef);
	MaterialTemplate*	GetMaterialTemplate(const ResourceID& id);

private:
	MaterialTemplate*	Find(const set<string>& id);
	MaterialTemplate*	Load(const ResourceID& id, const set<string>& MaterialDef);

	map<set<string>, MaterialTemplate*>		m_ResourcePool;
};


extern MaterialTemplateManager GMaterialTemplateManager;

//////////////////////////////////////////////////////////////////////////
// Modern material API (default parameter owner)

class MaterialInstance;

class Material : public MaterialBase, public enable_shared_from_this<Material>
{
public:
    explicit Material(const ShaderEffectPtr& effect);
    ~Material() override = default;

    shared_ptr<MaterialInstance> CreateInstance() const;

    bool SetFloat(const String& name, float v) override;
    bool SetFloat2(const String& name, const Vector2f& v) override;
    bool SetFloat3(const String& name, const Vector3f& v) override;
    bool SetFloat4(const String& name, const Vector4f& v) override;
    bool SetMatrix(const String& name, const Matrix4f& v) override;
    bool SetTexture(const String& name, Texture* tex) override;

    bool IsInstance() const override { return false; }
    bool HasOverride(const String& name) const override;
    shared_ptr<const Material> GetParentMaterial() const override;

    ShaderEffectPtr GetEffect() const override { return effect_; }
    bool TryGetResolvedValue(const String& name, ShaderValue& outValue) const override;
    void Bind() const override;

private:
    bool SetValueInternal(const String& name, const ShaderValue& value);

private:
    ShaderEffectPtr effect_;
    map<String, ShaderValue> defaultValues_;
};


}