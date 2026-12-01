#include <Caracal/Semantic/StaticIfBranches.h>

#include <Caracal/Syntax/NodeIndex.h>
#include <Caracal/Syntax/NodeLayout.h>

#include <algorithm>
#include <utility>

namespace Caracal
{
    bool StaticIfBranches::containsStaticIf(const CompilationUnit& unit, const std::vector<u32>& roots)
    {
        for (const auto index : roots)
        {
            const auto kind = unit.nodeBuffer.kind(index);
            if (kind == NodeKind::StaticIfStatement
                || (kind == NodeKind::TypeDefinitionStatement && typeBodyHasStaticIf(unit, index)))
            {
                return true;
            }
        }

        return false;
    }

    void StaticIfBranches::recordActiveBlocksInRoots(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, const std::vector<u32>& roots)
    {
        for (const auto index : roots)
        {
            if (unit.nodeBuffer.kind(index) == NodeKind::StaticIfStatement)
            {
                recordActiveBlocks(evaluator, unit, index);
            }
        }
    }

    void StaticIfBranches::recordActiveBlocksInTypeBodies(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, const std::vector<u32>& roots)
    {
        auto statements = roots;
        expandActiveBranches(unit, statements);
        for (const auto index : statements)
        {
            if (unit.nodeBuffer.kind(index) == NodeKind::TypeDefinitionStatement)
            {
                recordActiveBlocksInTypeBody(evaluator, unit, index);
            }
        }
    }

    void StaticIfBranches::recordActiveBlocksInTypeBody(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, u32 typeIndex)
    {
        auto members = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, NodeLayout::typeDefinition(unit.nodeBuffer, typeIndex).body, members);
        for (const auto member : members)
        {
            if (unit.nodeBuffer.kind(member) == NodeKind::StaticIfStatement)
            {
                recordActiveBlocks(evaluator, unit, member);
            }
        }
    }

    bool StaticIfBranches::typeBodyHasStaticIf(const CompilationUnit& unit, u32 typeIndex)
    {
        NodeLayout::collectChildren(unit.nodeBuffer, NodeLayout::typeDefinition(unit.nodeBuffer, typeIndex).body, m_childrenScratch);
        for (const auto member : m_childrenScratch)
        {
            if (unit.nodeBuffer.kind(member) == NodeKind::StaticIfStatement)
            {
                return true;
            }
        }

        return false;
    }

    void StaticIfBranches::recordActiveBlocks(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, u32 staticIfIndex)
    {
        const auto block = selectActiveBlock(evaluator, unit, staticIfIndex);
        m_activeBlocksByFile[unit.fileId][staticIfIndex] = block;
        if (block == InvalidNodeIndex)
        {
            return;
        }

        auto statements = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, block, statements);
        for (const auto statement : statements)
        {
            if (unit.nodeBuffer.kind(statement) == NodeKind::StaticIfStatement)
            {
                recordActiveBlocks(evaluator, unit, statement);
            }
        }
    }

    void StaticIfBranches::collectActiveChildren(const CompilationUnit& unit, u32 node, std::vector<u32>& children) const
    {
        NodeLayout::collectChildren(unit.nodeBuffer, node, children);
        expandActiveBranches(unit, children);
    }

    void StaticIfBranches::expandActiveBranches(const CompilationUnit& unit, std::vector<u32>& statements) const
    {
        const auto isStaticIf = [&unit](u32 statement) { return unit.nodeBuffer.kind(statement) == NodeKind::StaticIfStatement; };
        if (std::none_of(statements.begin(), statements.end(), isStaticIf))
        {
            return;
        }

        const auto original = std::move(statements);
        statements.clear();
        appendActiveStatements(unit, original, statements);
    }

    u32 StaticIfBranches::selectActiveBlock(CompileTimeEvaluator& evaluator, const CompilationUnit& unit, u32 staticIfIndex) const
    {
        auto branch = staticIfIndex;
        while (true)
        {
            const auto layout = NodeLayout::staticIfStatement(unit.nodeBuffer, branch);
            const auto condition = evaluator.evaluateCondition(unit, layout.condition);
            if (!condition.has_value())
            {
                return InvalidNodeIndex;
            }

            if (*condition)
            {
                return layout.thenBlock;
            }

            if (!layout.hasElse)
            {
                return InvalidNodeIndex;
            }

            if (unit.nodeBuffer.kind(layout.elseBranch) != NodeKind::StaticIfStatement)
            {
                return layout.elseBranch;
            }

            branch = layout.elseBranch;
        }
    }

    u32 StaticIfBranches::activeBlock(u16 fileId, u32 staticIfIndex) const
    {
        const auto file = m_activeBlocksByFile.find(fileId);
        if (file == m_activeBlocksByFile.end())
        {
            return InvalidNodeIndex;
        }

        const auto entry = file->second.find(staticIfIndex);
        if (entry == file->second.end())
        {
            return InvalidNodeIndex;
        }

        return entry->second;
    }

    void StaticIfBranches::appendActiveStatements(const CompilationUnit& unit, const std::vector<u32>& statements, std::vector<u32>& expanded) const
    {
        for (const auto statement : statements)
        {
            if (unit.nodeBuffer.kind(statement) != NodeKind::StaticIfStatement)
            {
                expanded.push_back(statement);
                continue;
            }

            const auto block = activeBlock(unit.fileId, statement);
            if (block == InvalidNodeIndex)
            {
                continue;
            }

            auto blockStatements = std::vector<u32>{};
            NodeLayout::collectChildren(unit.nodeBuffer, block, blockStatements);
            appendActiveStatements(unit, blockStatements, expanded);
        }
    }
}
