#include "AI/AIMarkdownRenderer.h"
#include "Core/FontManager.h"
#include "Core/ThemeManager.h"
#include "Widgets/Assistant/AssistantPanel.h"

#include <gtest/gtest.h>

#include <QLabel>
#include <QScopeGuard>
#include <QString>
#include <QTextBlock>
#include <QTextDocument>

using harken::studio::AIMarkdownRenderer::renderToHtml;

TEST(AIMarkdownRendererTest, ScriptTagIsEscapedNeverLive)
{
    const QString out = renderToHtml(QStringLiteral("<script>alert(1)</script>"));
    EXPECT_FALSE(out.contains(QStringLiteral("<script")));
}

TEST(AIMarkdownRendererTest, BoldTextIsHeavierThanItsSurroundingsAtAnyRoleWeight)
{
    using namespace harken::studio;
    auto& theme = ThemeManager::instance();
    const auto restore = qScopeGuard([&] { theme.cancelAppearancePreview(); });
    for (const int weight : {200, 400, 700, 800}) {
        SCOPED_TRACE(weight);
        auto appearance = theme.appearance();
        appearance.fonts[appearance.themeId][QStringLiteral("body")].weight = weight;
        appearance.fonts[appearance.themeId][QStringLiteral("title")].weight = weight;
        ASSERT_TRUE(theme.previewAppearance(appearance).ok());
        ASSERT_EQ(int(FontManager::instance().getFont(FontRole::Body).weight()), weight);

        const AIMessageWidget message(QStringLiteral("## Heading **headingbold**\n\nplain **bodybold**"));
        const auto* label = message.findChild<QLabel*>(QStringLiteral("aiMessageContent"));
        ASSERT_NE(label, nullptr);
        QTextDocument document;
        document.setDefaultFont(label->font());
        document.setHtml(label->text());
        int found = 0;
        for (auto block = document.begin(); block.isValid(); block = block.next())
            for (auto it = block.begin(); !it.atEnd(); ++it)
                if (it.fragment().text().contains(QStringLiteral("bold"))) {
                    ++found;
                    EXPECT_GT(it.fragment().charFormat().fontWeight(), weight);
                }
        EXPECT_EQ(found, 2);
    }
}
