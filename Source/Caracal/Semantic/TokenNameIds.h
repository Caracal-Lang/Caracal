#pragma once

#include <Caracal/CompilationContext.h>
#include <Caracal/Defines.h>

#include <vector>

namespace Caracal
{
    class TokenNameIds
    {
    public:
        [[nodiscard]] u32 nameIdOf(const CompilationUnit& unit, u32 node) const noexcept
        {
            return m_idsByFile[unit.fileId][unit.nodeBuffer.mainToken(node)];
        }

        [[nodiscard]] std::vector<u32>& idsOfFile(u16 fileId)
        {
            if (m_idsByFile.size() <= fileId)
            {
                m_idsByFile.resize(static_cast<size_t>(fileId) + 1);
            }

            return m_idsByFile[fileId];
        }

    private:
        std::vector<std::vector<u32>> m_idsByFile;
    };
}
