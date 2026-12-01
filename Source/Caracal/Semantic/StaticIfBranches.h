#pragma once

#include <Caracal/CompilationContext.h>
#include <Caracal/Defines.h>
#include <Caracal/Semantic/CompileTimeEvaluator.h>

#include <unordered_map>
#include <vector>

namespace Caracal
{
    class StaticIfBranches
    {
    public:
        [[nodiscard]] bool containsStaticIf(const CompilationUnit& unit, const std::vector<u32>& roots);
        void recordActiveBlocksInRoots(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, const std::vector<u32>& roots);
        void recordActiveBlocksInTypeBodies(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, const std::vector<u32>& roots);
        void collectActiveChildren(const CompilationUnit& unit, u32 node, std::vector<u32>& children) const;
        void expandActiveBranches(const CompilationUnit& unit, std::vector<u32>& statements) const;

    private:
        void recordActiveBlocks(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, u32 staticIfIndex);
        void recordActiveBlocksInTypeBody(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, u32 typeIndex);
        [[nodiscard]] bool typeBodyHasStaticIf(const CompilationUnit& unit, u32 typeIndex);
        // InvalidNodeIndex if no branch is active
        [[nodiscard]] u32 selectActiveBlock(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, u32 staticIfIndex) const;
        [[nodiscard]] u32 activeBlock(u16 fileId, u32 staticIfIndex) const;
        void appendActiveStatements(const CompilationUnit& unit, const std::vector<u32>& statements, std::vector<u32>& expanded) const;

        std::unordered_map<u16, std::unordered_map<u32, u32>> m_activeBlocksByFile;
        std::vector<u32> m_childrenScratch;
    };
}
