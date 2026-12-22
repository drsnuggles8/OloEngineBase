#include "OloEnginePCH.h"
#include "ShaderEditorPanel.h"
#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <fstream>

namespace OloEngine
{
    void ShaderEditorPanel::OnImGuiRender(bool* p_open)
    {
        if (!ImGui::Begin("Shader Editor", p_open, ImGuiWindowFlags_MenuBar))
        {
            ImGui::End();
            return;
        }

        // Menu bar
        if (ImGui::BeginMenuBar())
        {
            if (ImGui::BeginMenu("File"))
            {
                if (ImGui::MenuItem("Save", "Ctrl+S", false, m_Dirty))
                {
                    Save();
                }
                if (ImGui::MenuItem("Reload from Disk", nullptr, false, m_FileLoaded))
                {
                    if (m_Dirty)
                    {
                        auto const result = MessagePrompt::YesNoCancel(
                            "Unsaved Shader",
                            "The current shader has unsaved changes. Save before reloading?");

                        switch (result)
                        {
                            case MessagePromptResult::Yes:
                                if (!Save())
                                {
                                    ImGui::EndMenu();
                                    ImGui::EndMenuBar();
                                    ImGui::End();
                                    return;
                                }
                                break;
                            case MessagePromptResult::Cancel:
                                ImGui::EndMenu();
                                ImGui::EndMenuBar();
                                ImGui::End();
                                return;
                            case MessagePromptResult::No:
                            default:
                                break;
                        }
                    }
                    LoadFileContents(m_CurrentFilePath);
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Shader"))
            {
                if (ImGui::MenuItem("Recompile", nullptr, false, m_FileLoaded))
                {
                    if (m_Dirty)
                    {
                        if (!Save())
                        {
                            ImGui::EndMenu();
                            ImGui::EndMenuBar();
                            ImGui::End();
                            return;
                        }
                    }
                    auto shaderName = m_CurrentFilePath.stem().string();

                    u32 attempted = 0;
                    u32 succeeded = 0;
                    for (auto* library : { &Renderer3D::GetShaderLibrary(), &Renderer2D::GetShaderLibrary() })
                    {
                        if (!library->Exists(shaderName))
                            continue;
                        ++attempted;
                        if (library->Get(shaderName)->Reload())
                            ++succeeded;
                    }

                    if (attempted == 0)
                    {
                        m_CompileOutput = "Shader '" + shaderName + "' not found in any library.";
                    }
                    else if (succeeded == attempted)
                    {
                        m_CompileOutput = "Recompiled '" + shaderName + "' successfully.";
                    }
                    else
                    {
                        m_CompileOutput = "Failed to recompile '" + shaderName + "' in " + std::to_string(attempted - succeeded) +
                                          " of " + std::to_string(attempted) + " libraries. See the log for details.";
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }

        // File path display
        if (m_FileLoaded)
        {
            ImGui::TextWrapped("File: %s%s", m_CurrentFilePath.string().c_str(), m_Dirty ? " *" : "");
            ImGui::Separator();
        }
        else
        {
            ImGui::TextDisabled("No shader file open. Double-click a .glsl file in the Content Browser.");
            ImGui::End();
            return;
        }

        // Compile output
        if (!m_CompileOutput.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.2f, 0.8f, 0.2f, 1.0f));
            ImGui::TextWrapped("%s", m_CompileOutput.c_str());
            ImGui::PopStyleColor();
            ImGui::Separator();
        }

        // Text editor area — use InputTextMultiline with std::string overload (imgui_stdlib)
        if (ImVec2 const availSize = ImGui::GetContentRegionAvail(); ImGui::InputTextMultiline("##ShaderSource", &m_SourceCode, availSize))
        {
            m_Dirty = true;
        }

        ImGui::End();
    }

    void ShaderEditorPanel::OpenFile(const std::filesystem::path& filepath)
    {
        if (m_FileLoaded && m_CurrentFilePath == filepath)
        {
            return; // Already open
        }

        // Guard against clobbering unsaved edits when switching files
        if (m_Dirty && m_FileLoaded)
        {
            // Auto-save before switching to a different file
            if (!Save())
            {
                return; // Save failed — keep the current file open
            }
        }

        LoadFileContents(filepath);
    }

    bool ShaderEditorPanel::Save()
    {
        if (!m_FileLoaded || !m_Dirty)
        {
            return true;
        }

        std::ofstream out(m_CurrentFilePath, std::ios::out | std::ios::trunc);
        if (!out.is_open())
        {
            m_CompileOutput = "ERROR: Could not write to " + m_CurrentFilePath.string();
            return false;
        }
        out << m_SourceCode;
        out.close();
        m_Dirty = false;
        m_CompileOutput = "Saved " + m_CurrentFilePath.filename().string();
        return true;
    }

    void ShaderEditorPanel::LoadFileContents(const std::filesystem::path& filepath)
    {
        std::ifstream in(filepath, std::ios::in | std::ios::ate);
        if (!in.is_open())
        {
            m_CompileOutput = "ERROR: Could not open " + filepath.string();
            m_FileLoaded = false;
            return;
        }

        auto const size = in.tellg();
        in.seekg(0);

        // Read into a temporary so panel state stays consistent on failure
        std::string tmp(static_cast<size_t>(size), '\0');
        if (!in.read(tmp.data(), size))
        {
            m_CompileOutput = "ERROR: Read failed for " + filepath.string();
            m_FileLoaded = false;
            return;
        }
        in.close();

        // Commit — all panel state updated together
        m_SourceCode = std::move(tmp);
        // Reserve extra capacity for editing
        m_SourceCode.reserve(m_SourceCode.size() + 4096);

        m_CurrentFilePath = filepath;
        m_Dirty = false;
        m_FileLoaded = true;
        m_CompileOutput.clear();
    }
} // namespace OloEngine
