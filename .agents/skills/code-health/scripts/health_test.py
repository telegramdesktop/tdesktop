import contextlib
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import textwrap
from types import SimpleNamespace
import unittest

import atlas
import clones
import cmake_model
import cpp_text
import health
import includes
import metrics
import report
import review
import sources


def dedent(text):
    return textwrap.dedent(text).lstrip('\n')


CMAKE = dedent('''
    add_library(td_low OBJECT)
    add_library(tdesktop::td_low ALIAS td_low)
    target_precompile_headers(td_low PRIVATE ${src_loc}/low/low_pch.h)
    nice_target_sources(td_low ${src_loc}
    PRIVATE
        low/low_pch.h
        low/low.cpp
        low/low.h
    )
    target_link_libraries(td_low PUBLIC desktop-app::lib_base)
    add_executable(Telegram WIN32 MACOSX_BUNDLE)
    nice_target_sources(Telegram ${src_loc}
    PRIVATE
        app/app.cpp
        app/app.h
    )
    target_link_libraries(Telegram PRIVATE tdesktop::td_low)
''')

LOW = dedent('''
    #include "low/low.h"

    namespace Low {

    int Twice(int value) {
    	return value * 2;
    }

    } // namespace Low
''')

APP = dedent('''
    #include "app/app.h"
    #include "low/low.h"

    namespace App {

    int Run(
    		int value) {
    	return Low::Twice(value);
    }

    } // namespace App
''')

PANEL = dedent('''
    #include "low/low.h"

    namespace Low {

    class Panel {
    public:
    	void resize(int width);
    	void finalizeLayout(int width);

    private:
    	int _width = 0;

    };

    void Panel::resize(int width) {
    	if (_width != width) {
    		finalizeLayout(width);
    	}
    }

    // keeps the width positive, as std::max(width, 1) does in callers
    void Panel::finalizeLayout(int width) {
    	_width = width;
    }

    } // namespace Low
''')


class Repo:
    def __init__(self, files):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.git('init', '-q', '-b', 'dev')
        self.git('config', 'user.name', 'Fixture')
        self.git('config', 'user.email', 'fixture@example.invalid')
        self.write(files)
        self.git('add', '-A')
        self.git('commit', '-q', '-m', 'Initial.')

    def git(self, *args):
        return subprocess.run(
            ['git', '-C', str(self.root), *args],
            capture_output=True, check=True).stdout.decode()

    def write(self, files, newline=None):
        for path, text in files.items():
            target = self.root / path
            target.parent.mkdir(parents=True, exist_ok=True)
            if newline is None:
                target.write_text(text, encoding='utf-8')
            else:
                target.write_bytes(text.replace('\n', newline).encode('utf-8'))

    def remove(self, path):
        (self.root / path).unlink()


def fixture():
    src = 'Telegram/SourceFiles/'
    return {
        'Telegram/CMakeLists.txt': CMAKE,
        src + 'low/low_pch.h': '#pragma once\n',
        src + 'low/low.h': '#pragma once\n\nnamespace Low {\nint Twice(int value);\n} // namespace Low\n',
        src + 'low/low.cpp': LOW,
        src + 'app/app.h': '#pragma once\n',
        src + 'app/app.cpp': APP,
    }


class TextTests(unittest.TestCase):
    def test_functions_span_signature_to_closing_brace(self):
        found = cpp_text.functions(APP)
        self.assertEqual([(f.name, f.start, f.end) for f in found], [('Run', 6, 9)])

    def test_initializer_list_is_part_of_constructor(self):
        text = dedent('''
            Foo::Foo(int value)
            : _value(value)
            , _other(std::make_unique<Other>(
            	value)) {
            	init();
            }
        ''')
        found = cpp_text.functions(text)
        self.assertEqual([(f.name, f.lines) for f in found], [('Foo::Foo', 6)])

    def test_license_header_does_not_hide_the_first_function(self):
        text = dedent('''
            /*
            This file is part of Telegram Desktop,
            the official desktop application for the Telegram messaging service.
            */
            #include "app/app.h"

            namespace App {

            void First() {
            	run();
            }

            } // namespace App
        ''')
        self.assertEqual([f.name for f in cpp_text.functions(text)], ['First'])

    def test_aggregates_and_forward_declarations_are_not_functions(self):
        text = 'const auto kList = Items{\n\t1,\n};\nclass Foo;\nvoid Bar();\n'
        self.assertEqual(cpp_text.functions(text), [])

    def test_object_constructed_from_braces_is_not_a_function(self):
        text = 'base::options::toggle OptionFoo({\n\t.id = kOptionFoo,\n});\n'
        self.assertEqual(cpp_text.functions(text), [])

    def test_template_arguments_do_not_name_a_function(self):
        for head, name in (
            ('Fn<void()> Make()', 'Make'),
            ('Fn<void(Fn<void(int)>, void (*)(int))> Owner<int>::Make()', 'Make'),
            ('std::array<Fn<void()>, kSize> &Make ()', 'Make'),
            # read as if nothing was known about function types
            ('std::array<Fn<void()>, Size() + 1> Make()', 'void'),
            ('std::array<Fn<void()>, (Max() > Size()) ? 1 : 2> Make()', 'void'),
            ('Fn<void()> // see Size()\nMake()', 'void'),
            ('std::array<Fn<void()>, Get()->Size()> Make()', 'void'),
            ('std::array<int, Max() >= Size() ? 1 : 2> Make()', 'Max'),
            ('std::array<int, Max() >>= Size()> Make()', 'Max'),
            ('decltype(Fn<void()>(Factory{}.type())) Make()', 'void'),
            ('Range::operator std::pair<int, std::array<Fn<void()>, Size() + 1>>()', 'void'),
        ):
            with self.subTest(head=head):
                [found] = cpp_text.functions(head + ' {\n\treturn {};\n}\n')
                self.assertEqual(found.name.split('::')[-1], name)

    def test_class_members_are_counted(self):
        text = dedent('''
            class Foo final : public Bar {
            public:
            	void a();
            	[[nodiscard]] int b(
            		int value) const;

            private:
            	int _x = 0;
            	QString _y;

            };
        ''')
        [found] = cpp_text.classes(text)
        self.assertEqual((found.name, found.methods, found.fields), ('Foo', 2, 2))

    def test_block_comments_do_not_count_as_code(self):
        lines = cpp_text.code_lines('/*\nThis file is part of X\n*/\nint a = 0;')
        self.assertEqual([cpp_text.normalize(line) for line in lines],
                         ['', '', '', 'int a = 0;'])

    def test_numeric_literal_letters_are_not_names(self):
        literals = ('1e-4', '0x1F', '10ull', '0.5f', '.5f', '0b1010', '0x1.fp+2F',
                    "1'000ULL", '1e+4', '42_units')
        for literal in literals:
            with self.subTest(literal=literal):
                line = f'constexpr auto kScaled1 = kBaseStep * {literal} + kBaseStep;'
                self.assertEqual(review.identifiers(line),
                                 ['constexpr', 'auto', 'kScaled1', 'kBaseStep', 'kBaseStep'])

    def test_nonmatching_pattern_does_not_declare(self):
        self.assertFalse(metrics.declares('constexpr auto kEpsilon = 1e-4;', re.compile(r'\be\b')))


class GraphTests(unittest.TestCase):
    def setUp(self):
        self.repo = Repo(fixture())
        self.addCleanup(self.repo.temp.cleanup)

    def model_and_graph(self):
        tree = sources.from_worktree(self.repo.root)
        model = cmake_model.build(tree.files)
        return tree, model, includes.IncludeGraph(tree, model)

    def test_targets_and_pch(self):
        _, model, _ = self.model_and_graph()
        self.assertEqual(model.target_of('Telegram/SourceFiles/low/low.cpp'), 'td_low')
        self.assertEqual(model.pch['td_low'], 'Telegram/SourceFiles/low/low_pch.h')
        self.assertIn('td_low', model.dependencies('Telegram'))
        self.assertNotIn('Telegram', model.dependencies('td_low'))

    def test_upward_include_is_a_layering_violation(self):
        self.repo.write({'Telegram/SourceFiles/low/low.cpp': '#include "app/app.h"\n' + LOW})
        _, _, graph = self.model_and_graph()
        found = graph.layering()
        self.assertEqual([(v['from'], v['to']) for v in found], [('td_low', 'Telegram')])

    def test_wrapper_links_use_platform_union(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({
            'Telegram/CMakeLists.txt': CMAKE.replace(
                'target_link_libraries(Telegram PRIVATE tdesktop::td_low)\n',
                dedent('''
                    add_library(td_mac_bar OBJECT)
                    add_library(tdesktop::td_mac_bar ALIAS td_mac_bar)
                    nice_target_sources(td_mac_bar ${src_loc}
                    PRIVATE
                        mac_bar/mac_bar.h
                    )
                    add_library(td_win_bar OBJECT)
                    add_library(tdesktop::td_win_bar ALIAS td_win_bar)
                    nice_target_sources(td_win_bar ${src_loc}
                    PRIVATE
                        win_bar/win_bar.h
                    )
                    nice_target_link_libraries(Telegram
                    PRIVATE
                        tdesktop::td_mac_bar
                        tdesktop::td_win_bar
                    )
                ''')),
            src + 'mac_bar/mac_bar.h': '#pragma once\n',
            src + 'win_bar/win_bar.h': '#pragma once\n',
            src + 'app/app.cpp': ('#include "mac_bar/mac_bar.h"\n'
                                  '#include "win_bar/win_bar.h"\n' + APP),
        })
        _, _, graph = self.model_and_graph()
        crossed = {v['to'] for v in graph.layering() if v['from'] == 'Telegram'}
        with self.subTest('linked for macOS only'):
            self.assertNotIn('td_mac_bar', crossed)
        with self.subTest('linked for Windows only'):
            self.assertNotIn('td_win_bar', crossed)
        with self.subTest('not linked'):
            self.assertIn('td_low', crossed)

    def test_reach_and_weight(self):
        tree, _, graph = self.model_and_graph()
        costs = graph.costs()
        self.assertEqual(costs['reach']['Telegram/SourceFiles/low/low.h'], 2)
        self.assertEqual(costs['weight']['Telegram/SourceFiles/app/app.cpp'],
                         tree.lines('Telegram/SourceFiles/app/app.h')
                         + tree.lines('Telegram/SourceFiles/low/low.h'))


class CloneTests(unittest.TestCase):
    BODY = ''.join(f'\tauto value{i} = compute({i}, other{i});\n' for i in range(12))

    def test_repeated_block_is_found_once(self):
        files = {
            'Telegram/SourceFiles/a.cpp': 'void A() {\n' + self.BODY + '}\n',
            'Telegram/SourceFiles/b.cpp': 'void B() {\n' + self.BODY + '}\n',
        }
        [clone] = clones.find(files)
        self.assertEqual(clone['lines'], 12)
        self.assertEqual(clone['left']['path'], 'Telegram/SourceFiles/a.cpp')

    def test_mirrored_declarations_are_not_clones(self):
        decls = ''.join(f'\tvoid method{i}(int value);\n' for i in range(12))
        files = {
            'Telegram/SourceFiles/a.h': 'class A {\n' + decls + '};\n',
            'Telegram/SourceFiles/b.cpp': 'class Impl {\n' + decls + '};\n',
        }
        self.assertEqual(clones.find(files), [])


class UnusedTests(unittest.TestCase):
    def test_declared_but_never_called(self):
        repo = Repo(dict(fixture(), **{
            'Telegram/SourceFiles/low/low.h': '#pragma once\nint Twice(int value);\nint Thrice(int value);\n',
            'Telegram/SourceFiles/low/low.cpp': LOW + '\nint Thrice(int value) {\n\treturn value * 3;\n}\n',
        }))
        self.addCleanup(repo.temp.cleanup)
        tree = sources.from_worktree(repo.root)
        names = {item['name'] for item in metrics.unused_candidates(tree)}
        self.assertEqual(names, {'Run', 'Thrice'})

    def test_initializer_list_call_is_a_use(self):
        helper = 'int Label(int value) {\n\treturn value;\n}\n\n'
        owner = 'Owner::Owner(int value)\n: _first(value)\n, _label(Label(value)) {\n}\n'
        repo = Repo(dict(fixture(), **{
            'Telegram/SourceFiles/low/low.cpp': LOW + '\n' + helper + owner,
        }))
        self.addCleanup(repo.temp.cleanup)
        tree = sources.from_worktree(repo.root)
        names = {item['name'] for item in metrics.unused_candidates(tree)}
        self.assertNotIn('Label', names)

    def test_function_types_and_conversions_keep_the_scan_running(self):
        idle = 'Fn<void()> Idle() {\n\treturn nullptr;\n}\n\n'
        conversion = 'Range::operator std::pair<int, int>() const {\n\treturn { 0, 1 };\n}\n'
        repo = Repo(dict(fixture(), **{
            'Telegram/SourceFiles/low/low.cpp': LOW + '\n' + idle + conversion,
        }))
        self.addCleanup(repo.temp.cleanup)
        tree = sources.from_worktree(repo.root)
        names = {item['name'] for item in metrics.unused_candidates(tree)}
        self.assertIn('Idle', names)


class MapTests(unittest.TestCase):
    def test_map_naming_a_missing_file_is_stale(self):
        repo = Repo(dict(fixture(), **{
            'Telegram/SourceFiles/low/AGENTS.md': 'Pure helpers live in `low.cpp`; '
                                                  'paths in `low_paths.cpp`.\n',
        }))
        self.addCleanup(repo.temp.cleanup)
        tree = sources.from_worktree(repo.root)
        maps = report.map_references(tree)
        self.assertEqual(maps, {'Telegram/SourceFiles/low/AGENTS.md': {'missing': ['low_paths.cpp']}})


class CheckTests(unittest.TestCase):
    PARAMETERS = ('first', 'second', 'third', 'fourth', 'fifth',
                  'sixth', 'seventh', 'eighth', 'ninth', 'tenth')
    FIRST_EIGHT = PARAMETERS[:8]
    WITH_DEFAULTS = ('Fn<void()> done = nullptr', 'QSize size = QSize(1, 2)')
    WITHOUT_DEFAULTS = ('Fn<void()> done', 'QSize size')
    TEST_APP = 'Telegram/SourceFiles/tests/test_app.cpp'
    APP_HEADER = 'Telegram/SourceFiles/app/app.h'
    LOW_SOURCE = 'Telegram/SourceFiles/low/low.cpp'
    LOW_CROSSING = (f'{LOW_SOURCE}:1: includes {APP_HEADER} of target Telegram, '
                    'which td_low does not link')

    def setUp(self):
        self.repo = Repo(fixture())
        self.addCleanup(self.repo.temp.cleanup)

    def run_check(self, strict=False):
        tree = sources.from_worktree(self.repo.root)
        return review.check(tree, 'HEAD', False, strict)

    def run_staged_check(self):
        result = subprocess.run(
            [sys.executable, health.__file__, '--repo', str(self.repo.root),
             'check', '--staged'],
            capture_output=True, text=True)
        return result.returncode, result.stderr, result.stdout

    def test_clean_change(self):
        self.repo.write({'Telegram/SourceFiles/app/app.cpp': APP + '\n'})
        self.assertEqual(self.run_check(), ([], []))

    def test_new_upward_include_is_an_error(self):
        self.repo.write({'Telegram/SourceFiles/low/low.cpp': '#include "app/app.h"\n' + LOW})
        errors, _ = self.run_check()
        self.assertEqual(len(errors), 1)
        self.assertIn('does not link', errors[0])

    def test_staged_check_reads_cmake_from_index(self):
        low = self.LOW_SOURCE
        cmake = 'Telegram/CMakeLists.txt'
        linked = CMAKE.replace('(td_low PUBLIC desktop-app::lib_base)',
                               '(td_low PUBLIC desktop-app::lib_base Telegram)')
        self.assertNotEqual(linked, CMAKE)
        crossing = f'## Errors\n\n- {self.LOW_CROSSING}.\n\n'
        self.repo.write({low: '#include "app/app.h"\n' + LOW})
        self.repo.git('add', low)
        self.repo.write({cmake: linked})
        with self.subTest('link only in the working tree'):
            self.assertEqual(self.run_staged_check(), (1, '', crossing))
        self.repo.git('add', cmake)
        self.repo.write({cmake: CMAKE})
        with self.subTest('link staged'):
            self.assertEqual(self.run_staged_check(), (0, '', 'Code health check: clean.\n'))
        self.repo.git('reset', '-q', '--', cmake)
        self.repo.write({'Telegram/cmake/td_low_links.cmake':
                         'target_link_libraries(td_low PRIVATE Telegram)\n'})
        with self.subTest('link in a file outside the index'):
            self.assertEqual(self.run_staged_check(), (1, '', crossing))

    def test_staged_check_counts_existing_crossings_from_index(self):
        header = 'Telegram/SourceFiles/low/low.h'
        include = '#include "app/app.h"\n'
        self.repo.write({self.LOW_SOURCE: include + LOW})
        self.repo.git('add', self.LOW_SOURCE)
        self.repo.write({header: include + fixture()[header]})
        with self.subTest('include only in the working tree'):
            self.assertEqual(self.run_staged_check(),
                             (1, '', f'## Errors\n\n- {self.LOW_CROSSING}.\n\n'))
        self.repo.git('commit', '-qm', 'Existing crossing.', '--', header)
        with self.subTest('include committed at the base'):
            warning = f'{self.LOW_CROSSING} (1 such includes already exist).'
            self.assertEqual(self.run_staged_check(), (0, '', f'## Warnings\n\n- {warning}\n\n'))

    def test_oversized_file_may_not_grow(self):
        big = 'Telegram/SourceFiles/app/app.cpp'
        filler = ''.join(f'int Value{i}() {{\n\treturn {i};\n}}\n\n' for i in range(1100))
        self.repo.write({big: APP + filler})
        self.repo.git('commit', '-qam', 'Big.')
        self.repo.write({big: APP + filler + 'int Extra() {\n\treturn 0;\n}\n'})
        errors, warnings = self.run_check(strict=True)
        self.assertEqual(errors, [])
        self.assertFalse(any('grows' in w for w in warnings))
        feature = ''.join(f'int More{i}() {{\n\treturn {i};\n}}\n' for i in range(10))
        self.repo.write({big: APP + filler + feature})
        _, warnings = self.run_check()
        self.assertTrue(any('grows' in w for w in warnings))
        errors, _ = self.run_check(strict=True)
        self.assertTrue(any('grows' in e for e in errors))

    def test_copy_paste_is_reported(self):
        body = ''.join(f'\tauto value{i} = compute({i}, other{i});\n' for i in range(12))
        self.repo.write({'Telegram/SourceFiles/low/low.cpp': LOW + 'void A() {\n' + body + '}\n'})
        self.repo.git('commit', '-qam', 'A.')
        self.repo.write({'Telegram/SourceFiles/app/app.cpp': APP + 'void B() {\n' + body + '}\n'})
        _, warnings = self.run_check()
        self.assertTrue(any('repeats' in w for w in warnings))

    def signature(self, end, name='Combine', extra=(), head='int', names=PARAMETERS):
        """`<head> <name>(` with one-per-line `int` parameters, by default the
        ten `PARAMETERS`, and `extra` ones, closed by `end`: `);` declares
        it, `) {` opens its body."""
        indent = '\t' if end == ');' else '\t\t'
        parameters = [f'int {parameter}' for parameter in names] + list(extra)
        return (f'{head} {name}(\n' + ',\n'.join(indent + item for item in parameters)
                + end + '\n')

    def in_namespace(self, text, code):
        """`text` with `code` added at the end of its namespace."""
        at = text.rindex('} // namespace ')
        return text[:at] + code + '\n' + text[at:]

    def declared(self, **signature):
        header = fixture()['Telegram/SourceFiles/low/low.h']
        return self.in_namespace(header, self.signature(');', **signature))

    def defined(self, text, end=') {', **signature):
        return self.in_namespace(text, self.signature(end, **signature)
                                 + '\treturn first + tenth;\n}\n')

    def owner(self, *members, derived=False):
        """low.h with `class Owner` declaring `members`; a `derived` one
        overrides `Base`, which declares `combine` const on one line."""
        line = ', '.join(f'int {parameter}' for parameter in self.PARAMETERS)
        head = 'class Owner {'
        if derived:
            head = (f'class Base {{\npublic:\n\tvirtual int combine({line}) const = 0;\n\n}};\n\n'
                    'class Owner : public Base {')
        header = fixture()['Telegram/SourceFiles/low/low.h']
        return self.in_namespace(header, head + '\npublic:\n' + ''.join(members) + '\n};\n')

    def repeats(self, *copies):
        """The check's messages for (path:start-end, lines, source path:line)."""
        src = 'Telegram/SourceFiles/'
        return [f'{src}{where}: repeats {lines} lines of {src}{source}; '
                f'reuse or promote it instead.' for where, lines, source in copies]

    def test_declaration_and_its_definition_are_not_copies(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({
            src + 'low/low.h': self.declared(),
            src + 'low/low.cpp': self.defined(LOW),
        })
        self.assertEqual(self.run_check(), ([], []))
        self.assertEqual(self.run_check(strict=True), ([], []))

    def test_declaration_of_a_committed_definition_is_not_a_copy(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({src + 'low/low.cpp': self.defined(LOW)})
        self.repo.git('commit', '-qam', 'Combine.')
        self.repo.write({src + 'low/low.h': self.declared()})
        self.assertEqual(self.run_check(), ([], []))
        self.assertEqual(self.run_check(strict=True), ([], []))

    def test_repeated_call_wiring_is_reported(self):
        src = 'Telegram/SourceFiles/'

        def arguments(indent, end):
            return ',\n'.join(indent + name for name in self.PARAMETERS) + end + '\n'

        in_bodies = ('int Total() {\n\tconst auto total = Combine(\n'
                     + arguments('\t\t', ');') + '\treturn total;\n}\n\n'
                     'bool Positive() {\n\tif (Combine(\n' + arguments('\t\t\t', ') > 0) {')
                     + '\t\treturn true;\n\t}\n\treturn false;\n}\n')
        at_namespace = ('const auto kCombined = Combine(\n' + arguments('\t', ',')
                        + '\t[] {\n\t\treturn 1;\n\t});\n\n'
                        'void Use() {\n\tconst auto combined = Combine(\n'
                        + arguments('\t\t', ',') + '\t\tcallback);\n}\n')
        cases = (
            ('initializer and condition', in_bodies, self.repeats(
                ('low/low.cpp:11-19', 9, 'low/low.cpp:26'),
                ('low/low.cpp:26-34', 9, 'low/low.cpp:11'))),
            ('namespace initializer and body call', at_namespace, self.repeats(
                ('low/low.cpp:10-19', 10, 'low/low.cpp:26'),
                ('low/low.cpp:26-35', 10, 'low/low.cpp:10'))),
        )
        for title, calls, expected in cases:
            with self.subTest(title):
                self.repo.write({src + 'low/low.cpp': self.in_namespace(LOW, calls)})
                self.assertEqual(self.run_check(), ([], expected))
                self.assertEqual(self.run_check(strict=True), (expected, []))

    def test_copied_definition_is_reported(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({
            src + 'low/low.h': self.declared(),
            src + 'low/low.cpp': self.defined(LOW),
        })
        self.repo.git('commit', '-qam', 'Combine.')
        self.repo.write({src + 'app/app.cpp': self.defined(APP)})
        expected = self.repeats(('app/app.cpp:11-22', 12, 'low/low.cpp:9'))
        self.assertEqual(self.run_check(), ([], expected))
        self.assertEqual(self.run_check(strict=True), (expected, []))

    def test_other_signatures_are_still_reported(self):
        src = 'Telegram/SourceFiles/'
        cases = (
            ('another overload', {'extra': ('bool flag',)}, {'extra': ('int last',)},
             ('low/low.h:5-15', 11, 'low/low.cpp:9')),
            ('another function', {'name': 'Other'}, {},
             ('low/low.h:6-14', 9, 'low/low.cpp:10')),
        )
        for title, definition, declaration, copy in cases:
            with self.subTest(title):
                self.repo.write({
                    src + 'low/low.h': fixture()[src + 'low/low.h'],
                    src + 'low/low.cpp': self.defined(LOW, **definition),
                })
                self.repo.git('commit', '-qam', title)
                self.repo.write({src + 'low/low.h': self.declared(**declaration)})
                self.assertEqual(self.run_check(), ([], self.repeats(copy)))

    def test_method_declaration_and_its_definition_are_not_copies(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({
            src + 'low/low.h': self.owner(
                '\t' + self.signature(') const override;', name='combine'), derived=True),
            src + 'low/low.cpp': self.defined(
                LOW, ') const -> int {', name='Owner::combine', head='auto'),
        })
        self.assertEqual(self.run_check(), ([], []))
        self.assertEqual(self.run_check(strict=True), ([], []))

    def test_qualified_overloads_are_still_reported(self):
        src = 'Telegram/SourceFiles/'
        line = ', '.join(f'int {parameter}' for parameter in self.PARAMETERS)
        expected = self.repeats(('low/low.h:9-17', 9, 'low/low.cpp:10'))
        for title, existing, added in (
                ('const overload', '', ' const'),
                ('ref-qualified overload', ' &', ' &&')):
            with self.subTest(title):
                declaration = f'\tint combine({line}){existing};\n'
                self.repo.write({
                    src + 'low/low.h': self.owner(declaration),
                    src + 'low/low.cpp': self.defined(
                        LOW, f'){existing} {{', name='Owner::combine'),
                })
                self.repo.git('commit', '-qam', title)
                self.repo.write({src + 'low/low.h': self.owner(
                    declaration, '\t' + self.signature(f'){added};', name='combine'))})
                self.assertEqual(self.run_check(), ([], expected))
                self.assertEqual(self.run_check(strict=True), (expected, []))

    def test_declaration_with_defaults_and_its_definition_are_not_copies(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({
            src + 'low/low.h': self.declared(
                names=self.FIRST_EIGHT, extra=self.WITH_DEFAULTS),
            src + 'low/low.cpp': self.defined(
                LOW, names=self.FIRST_EIGHT, extra=self.WITHOUT_DEFAULTS),
        })
        self.assertEqual(self.run_check(), ([], []))
        self.assertEqual(self.run_check(strict=True), ([], []))

    def test_declaration_with_defaults_of_a_committed_definition_is_not_a_copy(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({src + 'low/low.cpp': self.defined(
            LOW, names=self.FIRST_EIGHT, extra=self.WITHOUT_DEFAULTS)})
        self.repo.git('commit', '-qam', 'Combine.')
        self.repo.write({src + 'low/low.h': self.declared(
            names=self.FIRST_EIGHT, extra=self.WITH_DEFAULTS)})
        self.assertEqual(self.run_check(), ([], []))
        self.assertEqual(self.run_check(strict=True), ([], []))

    def test_declaration_with_other_parameters_is_still_reported(self):
        src = 'Telegram/SourceFiles/'
        header = fixture()[src + 'low/low.h']
        # Reading a default past its end would swallow `close` and match this.
        shorter = ('const char *open',)
        expected = self.repeats(('low/low.h:5-13', 9, 'low/low.cpp:9'))
        cases = (
            ('another type', ');', self.WITH_DEFAULTS, ('Fn<void()> done', 'QPoint size')),
            ('shorter overload', ');',
             ('const char *open = "("', 'const char *close = ")"'), shorter),
            ('raw string defaults', ');',
             ('const char *open = R"tag("[")tag"', 'const char *close = R"tag("]")tag"'),
             shorter),
            ('URL defaults', '\n);',
             ('const char *open = "https://one"', 'const char *close = "https://two"'),
             shorter),
            ('defaults on the definition', ');', self.WITHOUT_DEFAULTS, self.WITH_DEFAULTS),
        )
        for title, end, declaration, definition in cases:
            with self.subTest(title):
                self.repo.write({
                    src + 'low/low.h': header,
                    src + 'low/low.cpp': self.defined(
                        LOW, names=self.FIRST_EIGHT, extra=definition),
                })
                self.repo.git('commit', '-q', '--allow-empty', '-am', title)
                self.repo.write({src + 'low/low.h': self.in_namespace(header, self.signature(
                    end, names=self.FIRST_EIGHT, extra=declaration))})
                self.assertEqual(self.run_check(), ([], expected))
                self.assertEqual(self.run_check(strict=True), (expected, []))

    def test_removed_definition_still_mentioned_is_reported(self):
        platform = 'Telegram/SourceFiles/platform/win/specific_win.cpp'
        self.repo.write({platform: 'int Native() {\n\treturn Low::Twice(1);\n}\n'})
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Platform.')
        self.repo.write({'Telegram/SourceFiles/low/low.cpp': LOW.replace(
            'int Twice(int value) {\n\treturn value * 2;\n}\n\n', '')})
        _, warnings = self.run_check()
        stranded = [w for w in warnings if w.startswith('Twice:')]
        self.assertEqual(len(stranded), 1)
        self.assertIn(platform, stranded[0])
        self.assertIn('low/low.h', stranded[0])

    def test_function_returning_a_function_type_is_known_by_its_name(self):
        src = 'Telegram/SourceFiles/'
        make = 'Fn<void()> Make(int value) {\n\treturn nullptr;\n}\n'
        header = 'Fn<void()> Make(int value);\n'
        owner = 'class Owner {\n\tFn<void()> handler() const;\n\tFn<void(void (*)(int))> _done;\n};\n'
        use = 'std::array<Fn<void()>, (Max() > Make(1)) ? 2 : 1> list;\n'
        members = 'void Use() {\n\thandler();\n\t_done();\n}\n'
        platform = src + 'platform/mac/use_mac.mm'
        self.repo.write({src + 'low/make.h': header + owner, src + 'low/make.cpp': make,
                         platform: use + members})
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Make.')

        self.repo.write({src + 'low/make.cpp': '\n'})
        tree = sources.from_worktree(self.repo.root)
        with self.subTest('the definition was removed'):
            self.assertEqual(review.stranded(tree, 'HEAD', False), [
                ('Make', [(src + 'low/make.h', 1), (platform, 1)])])
        for head in ('std::array<Fn<void()>, // more than > zero\n\tMake(1)> Get()',
                     'decltype(std::array<Fn<void()>,\n\tMake(1) + 1>{}) Get()'):
            with self.subTest('a use in a return type', head=head):
                tree.files[platform] = head + ' {\n\treturn {};\n}\n'
                self.assertEqual(review.stranded(tree, 'HEAD', False), [
                    ('Make', [(src + 'low/make.h', 1), (platform, 2)])])

        self.repo.write({src + 'low/make.cpp': make, platform: '\n'})
        tree = sources.from_worktree(self.repo.root)
        with self.subTest('the last uses were removed'):
            self.assertEqual([name for name, _ in review.orphaned(tree, 'HEAD', False)],
                             ['Make', '_done', 'handler'])
        for text in (use, use.replace('Max()', "Max(u')')"), 'std::array<Fn<void()>, Make(1)> slots;\n',
                     'std::array<Fn<void()>, Get()->Make(1)> slots;\n',
                     'Fn<void()> slots[Make(1)];\n',
                     '\t&& std::is_same_v<decltype(a), int> && Make(1)\n',
                     'Fn<int()> Make = &Other::Make;\n',
                     'Fn<int()> Make(QString url = u"https://example.org"_q, int f = Other::Make());\n'):
            with self.subTest('a use remains', text=text):
                tree.files[platform] = text
                self.assertEqual([name for name, _ in review.orphaned(tree, 'HEAD', False)],
                                 ['_done', 'handler'])

    def test_use_after_a_web_address_is_a_use(self):
        src = 'Telegram/SourceFiles/'
        platform = src + 'platform/mac/use_mac.mm'
        use = ('auto a = Combine("https://example.org/Twice", Low::Twice(1)); // Twice\n'
               'auto b = "https://" "Twice"; // see "https://example.org", Twice()\n')
        self.repo.write({platform: use})
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Platform.')
        self.repo.write({src + 'low/low.cpp': 'namespace Low {\n}\n', src + 'low/low.h': '#pragma once\n',
                         src + 'app/app.cpp': APP.replace('Low::Twice(value)', 'value')})
        tree = sources.from_worktree(self.repo.root)
        with self.subTest('the definition was removed'):
            self.assertEqual(review.stranded(tree, 'HEAD', False), [('Twice', [(platform, 1)])])

        self.repo.write({src + 'low/low.cpp': LOW})
        with self.subTest('the use after the address remains'):
            self.assertEqual(self.run_check(), ([], []))
        self.repo.git('commit', '-qam', 'The address stands beside the last use.')
        self.repo.write({platform: use.replace('Low::Twice(1)', '1')})
        with self.subTest('the change removed it'):
            _, warnings = self.run_check()
            self.assertEqual([w.split(':')[0] for w in warnings if 'last use' in w], ['Twice'])

    def test_enum_names_are_not_mentions_of_a_removed_function(self):
        src = 'Telegram/SourceFiles/'
        path = src + 'platform/mac/use_mac.mm'
        self.repo.write({
            src + 'low/kind.h': 'namespace Low {\nenum class Twice { First };\nusing Kind = Twice;\n}\n',
            src + 'low/low.h': 'namespace Low {\nKind Twice();\n'
                'class [[deprecated("Use Wrapper<T>")]] Old {};\n}\n',
            src + 'low/low.cpp': 'namespace Low {\n\nKind Twice() {\n\treturn Kind();\n}\n\n}\n',
            src + 'app/app.cpp': APP.replace('Low::Twice(value)', 'int(Low::Kind())'),
            src + 'platform/win/show_win.cpp': dedent('''
                namespace Window {
                enum class Twice : char { First };
                class Section {
                	enum class Mode { Grid, Twice };
                	void show(Twice twice, bool grid);
                	Mode _mode = Mode::Twice;
                	Window::Twice _twice = Window::Twice();
                };
                } // namespace Window
                '''),
        })
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Enums.')
        self.repo.write({
            src + 'low/low.h': '#pragma once\n',
            src + 'low/low.cpp': 'namespace Low {\n}\n',
        })
        self.assertEqual(self.run_check(), ([], []))

        tree = sources.from_worktree(self.repo.root)
        for text, *lines in (
            ('auto a = Low::Twice(); Window::Twice b = {};\n', 1),
            ('void Use(Twice twice, int value = int(Twice()));\n', 1),
            ('auto a = &Low::Twice;\nauto b = Apply(Twice);\n', 1, 2),
            ('auto a = &\n\tMode::Twice;\nauto b = Mode::Twice\n\t(1);\n', 2, 3),
            ('auto a = (Twice and (b));\n', 1),
            ('enum\n\tLow::Twice value = Low::Twice();\n', 2),
            ('int a;\nenum Low::Twice value = Low::Twice();\n', 2),
            ('#define ar\\\ngs ()\nauto a = Low::Twice args;\n', 3),
            ('#define ANY "#define /*"\n#define args ()\n/* */\nauto a = Low::Twice args;\n', 4),
            ('%:define args ()\nauto a = Low::Twice args;\n', 2),
            ('#define USE(args) "//" \\\n\tLow::Twice args;\n', 2),
            ('#define USE(args) /*\n*/ Low::Twice args;\n', 2),
            ('auto a = "Twice other;";\n', 1),
            ('auto a = R"(\nTwice other;\n)";\n', 2),
            ('namespace\nMode = Low;\nauto a = Apply(Mode::Twice);\n', 3),
            ('namespace /* { */ Mode = Low;\nauto a = Apply(Mode::Twice);\n', 2),
            ('namespace App::Mode {\nauto a = Apply(Mode::Twice);\n}\n', 2),
            ('#define NS \\\n\tnamespace\nint a;\nNS Mode = Low;\nauto b = Apply(Mode::Twice);\n', 5),
            ('#define Mode Low\nauto a = Apply(Mode::Twice);\n', 2),
            ('#define Twice Other\nvoid Use(Twice twice);\n', 1, 2),
        ):
            with self.subTest(text=text):
                tree.files[path] = text
                left = dict(review.stranded(tree, 'HEAD', False))['Twice']
                self.assertEqual([number for where, number in left if where == path], lines)

        for name, text in (
            ('Twice', 'enum class Low { Twice };\nauto a = Apply(Low::Twice);\n'),
            ('Old', 'enum class Old { First };\nvoid Set(Low::Old old);\n'),
        ):
            with self.subTest('the change removed the namespace or a class', name=name):
                tree.files = {path: text}
                self.assertEqual(review.stranded(tree, 'HEAD', False), [
                    (name, [(path, 1), (path, 2)])])

    def test_untracked_new_file_is_checked(self):
        filler = ''.join(f'int Value{i}() {{\n\treturn {i};\n}}\n\n' for i in range(1100))
        self.repo.write({'Telegram/SourceFiles/app/big.cpp': filler})
        errors, _ = self.run_check()
        self.assertTrue(any('new file starts at' in e for e in errors), errors)

    def test_known_crossing_is_a_warning(self):
        self.repo.write({'Telegram/SourceFiles/low/low.h': '#include "app/app.h"\n#pragma once\n'})
        self.repo.git('commit', '-qam', 'Existing crossing.')
        self.repo.write({'Telegram/SourceFiles/low/low.cpp': '#include "app/app.h"\n' + LOW})
        errors, warnings = self.run_check()
        self.assertEqual(errors, [])
        self.assertTrue(any('already exist' in w for w in warnings), warnings)

    def include_from_test_app(self, *listed):
        """Add an unlinked test_app target; listed adds its extra sources."""
        names = ''.join(f'    {name}\n' for name in (*listed, 'tests/test_app.cpp'))
        self.repo.write({
            'Telegram/cmake/test_app.cmake': (
                'add_executable(test_app)\n'
                'nice_target_sources(test_app ${src_loc}\nPRIVATE\n' + names + ')\n'),
            self.TEST_APP: '#include "app/app.h"\n\nint main() {\n\treturn 0;\n}\n',
        })
        tree = sources.from_worktree(self.repo.root)
        model = cmake_model.build(tree.files)
        self.assertEqual(model.target_of(self.TEST_APP), 'test_app')
        self.assertEqual(model.target_of(self.APP_HEADER), 'Telegram')
        self.assertNotIn('Telegram', model.dependencies('test_app'))
        graph = includes.IncludeGraph(tree, model)
        return [(v['path'], v['include'], v['from'], v['to']) for v in graph.layering()]

    def test_including_its_own_listed_header_crosses_nothing(self):
        rows = self.include_from_test_app('app/app.h')
        with self.subTest('layering'):
            self.assertEqual(rows, [])
        with self.subTest('check'):
            self.assertEqual(self.run_check(), ([], []))
        with self.subTest('strict check'):
            self.assertEqual(self.run_check(strict=True), ([], []))

    def test_including_an_unlisted_header_still_crosses(self):
        rows = self.include_from_test_app()
        with self.subTest('layering'):
            self.assertEqual(rows, [(self.TEST_APP, self.APP_HEADER, 'test_app', 'Telegram')])
        error = (f'{self.TEST_APP}:1: includes {self.APP_HEADER} of target Telegram, '
                 f'which test_app does not link.')
        with self.subTest('check'):
            self.assertEqual(self.run_check(), ([error], []))
        with self.subTest('strict check'):
            self.assertEqual(self.run_check(strict=True), ([error], []))

    def test_platform_file_mention_of_removed_method_is_reported(self):
        src = 'Telegram/SourceFiles/'
        method = 'int Panel::uniqueRadius() const {\n\treturn 4;\n}\n'
        mm = src + 'platform/mac/specific_mac.mm'
        self.repo.write({
            src + 'low/low.cpp': LOW + '\n' + method,
            mm: 'void Use(Holder *holder) {\n\tuse(holder->panel()->uniqueRadius());\n}\n',
        })
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Panel.')
        self.repo.write({src + 'low/low.cpp': LOW + '\n'})
        _, warnings = self.run_check()
        self.assertTrue(any(w.startswith('uniqueRadius:') and mm in w for w in warnings), warnings)

    def test_removed_method_counts_only_files_naming_its_class(self):
        src = 'Telegram/SourceFiles/'
        method = 'int Panel::radius() const {\n\treturn 4;\n}\n'
        self.repo.write({
            src + 'low/low.cpp': LOW + '\n' + method,
            src + 'app/other.cpp': 'void Paint() {\n\tconst auto radius = 2;\n\tuse(radius);\n}\n',
            src + 'app/user.cpp': 'void Use(Panel *panel) {\n\tuse(panel->radius());\n}\n',
        })
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Panel.')
        self.repo.write({src + 'low/low.cpp': LOW + '\n'})
        _, warnings = self.run_check()
        stranded = [w for w in warnings if w.startswith('radius:')]
        self.assertEqual(len(stranded), 1, warnings)
        self.assertIn('app/user.cpp', stranded[0])
        self.assertNotIn('app/other.cpp', stranded[0])

    def test_local_variables_are_not_mentions_of_a_removed_method(self):
        src = 'Telegram/SourceFiles/'
        path = src + 'app/paint.cpp'
        local = dedent('''
            void Paint(PanelStyle st) {
            	const auto radius = 2;
            	const auto left = st.wide ? (st.skip / 2) : 0;
            	p.drawText(left, radius, st.text);
        ''')
        self.repo.write({
            src + 'low/low.cpp': LOW + ''.join(
                f'\nint Panel::{name}() const {{\n\treturn 4;\n}}\n'
                for name in ('radius', 'shared', 'height', 'width')
            ) + '\nint Panel::shared/* static */(int index) {\n\treturn index;\n}\n'
                '\nint Panel::WIDTH_ALIAS(int index) {\n\treturn index;\n}\n',
            src + 'app/app.h': '// Windows callbacks we define:\n'
                '#define/**/ member(name) take(&Panel::name)\n'
                'constexpr auto kHelp = "#define' + ' ' * 40 + '<name>";\n',
            src + 'app/names.h': '#define height ptr = MEMBER(height); const auto other\n'
                '#define WIDTH_ALIAS width\n',
            path: local + '}\n',
        })
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Panel.')
        self.repo.write({src + 'low/low.cpp': LOW + '\n'})
        self.assertEqual(self.run_check(), ([], []))

        tree = sources.from_worktree(self.repo.root)
        for text, *lines in (
            ('\tp.drawText(st.panel->radius(), radius);\n', 5, 5),
            ('\tp.drawText(&Panel::radius);\n', 5),
            ('\tp.drawText(&Panel::\\\nradius);\n', 6),
            ('\tp.drawText(radius());\n', 5),
            ('\tauto radius = radius();\n', 5),
            ('\tp.member(radius);\n', 5),
            ('#define USE(call) \\\n\tp.call(radius);\n', 2, 4, 6),
            ('#define USE(call) /*\n*/ p.call(radius);\n', 2, 4, 6),
        ):
            with self.subTest(text=text):
                tree.files[path] = local + text + '}\n'
                self.assertEqual(review.stranded(tree, 'HEAD', False), [
                    ('radius', [(path, number) for number in lines])])

        win = src + 'platform/win/window_win.cpp'
        tree.files[path] = local + '}\n'
        tree.files[win] = 'void Paint() {\n\tpanel->radius();\n}\n'
        self.assertEqual(review.stranded(tree, 'HEAD', False), [('radius', [(win, 2)])])
        del tree.files[win]

        derived = 'struct Other : Panel {\n\tvoid paint() {\n\t\tp.drawText(shared);\n\t}\n};\n'
        for name, reason, text, *lines in (
            ('shared', 'a static overload is removed too', derived, 3),
            ('width', 'a macro spells the static overload', derived.replace('shared', 'width'), 3),
            ('height', 'a macro has the name', local.replace('radius', 'height'), 2, 4),
        ):
            with self.subTest(reason):
                tree.files[path] = text
                self.assertIn((name, [(path, number) for number in lines]),
                              review.stranded(tree, 'HEAD', False))

    def test_language_file_mentions_only_its_keys(self):
        src = 'Telegram/SourceFiles/'
        lang = dedent('''
            /*
            Licence.
            */
            "lng_links" = "Only **t.me/** links.";
            "lng_low#one" = "{count} Boosts";
            "lng_low#other" = "{count} Boosts";
            "lng_kept" = "Helper";
        ''')
        helper = 'int Helper() {\n\treturn 1;\n}\n'
        self.repo.write({
            sources.LANG_FILE: lang,
            src + 'low/words.cpp': helper + '\nint Boosts() {\n\treturn 1;\n}\n'
                '\nint other() {\n\treturn 1;\n}\n',
            src + 'app/use.cpp': 'void Use() {\n\ttr::lng_low(tr::now);\n}\n',
        })
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Texts.')
        self.repo.write({
            sources.LANG_FILE: lang.replace('Helper', 'Kept'),
            src + 'low/words.cpp': helper,
            src + 'app/use.cpp': 'void Use() {\n}\n',
        })
        self.assertEqual(self.run_check(), ([], [
            'lng_low: the change removed its last use; only its definition remains at '
            f'{sources.LANG_FILE}:5, {sources.LANG_FILE}:6; remove it too.']))

    def test_removed_last_use_reports_orphaned_helper(self):
        src = 'Telegram/SourceFiles/'
        helper = 'int Helper(int value) {\n\treturn value + 1;\n}\n\n'
        caller = 'int Caller(int value) {\n\treturn Helper(value);\n}\n'
        self.repo.write({src + 'low/low.cpp': LOW + '\n' + helper + caller})
        self.repo.git('commit', '-qam', 'Helper.')
        self.repo.write({src + 'low/low.cpp': LOW + '\n' + helper})
        _, warnings = self.run_check()
        self.assertTrue(any(w.startswith('Helper:') and 'last use' in w for w in warnings), warnings)

    def test_else_branch_call_is_a_use(self):
        src = 'Telegram/SourceFiles/'
        helpers = ('int Helper(int value) {\n\treturn value + 1;\n}\n\n'
                   'int Fallback(int value) {\n\treturn value - 1;\n}\n\n')
        branches = dedent('''
            int Pick(bool flag, int value) {
            	return flag
            		? value
            		: Helper(value);
            }

            int Chain(bool flag, bool other, int value) {
            	return flag
            		? 0
            		: other
            		? Apply([=] {
            			return value;
            		})
            		: Fallback(value);
            }
        ''')
        plain = '\nint Plain(int value) {\n\treturn Helper(value) + Fallback(value);\n}\n'
        self.repo.write({src + 'low/low.cpp': LOW + '\n' + helpers + branches + plain})
        self.repo.git('commit', '-qam', 'Helpers.')
        self.repo.write({src + 'low/low.cpp': LOW + '\n' + helpers + branches
                         + plain.replace('Helper(value) + Fallback(value)', 'value')})
        self.assertEqual(self.run_check(), ([], []))

    def test_removed_else_branch_call_reports_orphaned_helper(self):
        src = 'Telegram/SourceFiles/'
        helper = 'int Helper(int value) {\n\treturn value + 1;\n}\n\n'
        pick = ('int Pick(bool flag, int value) {\n\treturn flag\n'
                '\t\t? value\n\t\t: Helper(value);\n}\n')
        self.repo.write({src + 'low/low.cpp': LOW + '\n' + helper + pick})
        self.repo.git('commit', '-qam', 'Helper.')
        self.repo.write({src + 'low/low.cpp': LOW + '\n' + helper
                         + pick.replace(': Helper(value);', ': value + 1;')})
        _, warnings = self.run_check()
        orphans = [w.split(':')[0] for w in warnings if 'last use' in w]
        self.assertEqual(orphans, ['Helper'], warnings)

    def test_initializers_still_define_their_fields(self):
        src = 'Telegram/SourceFiles/'
        owner = dedent('''
            class Owner {
            public:
            	Owner()
            	: _first(0)
            	, _second{ 0 } {
            	}
            	Owner(int value);

            	[[nodiscard]] int sum() const;

            private:
            	int _first = 0;
            	int _second = 0;

            };

            Owner::Owner(int value)
            : _first(value)
            , _second{ value } {
            }

            int Owner::sum() const {
            	return _first + _second;
            }
        ''')
        self.repo.write({src + 'low/owner.cpp': owner})
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Owner.')
        self.repo.write({src + 'low/owner.cpp': owner.replace('_first + _second', '0')})
        _, warnings = self.run_check()
        orphans = [w.split(':')[0] for w in warnings if 'last use' in w]
        self.assertEqual(sorted(orphans), ['_first', '_second'], warnings)

    def test_base_class_mention_is_a_use(self):
        src = 'Telegram/SourceFiles/'
        base = 'class Host {\npublic:\n\tvirtual ~Host() = default;\n};\n'
        impl = 'class Engine::Impl final : public Host {\n};\n'
        user = 'class Fake final : public Host {\n};\n'
        self.repo.write({
            src + 'low/host.h': '#pragma once\n\n' + base,
            src + 'low/engine.cpp': impl,
            src + 'low/fake.cpp': user,
        })
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Host.')
        self.repo.remove(src + 'low/fake.cpp')
        _, warnings = self.run_check()
        self.assertFalse(any(w.startswith('Host:') for w in warnings), warnings)

    def test_removed_last_use_reports_orphaned_style_and_key(self):
        src = 'Telegram/SourceFiles/'
        style = 'using "ui/basic.style";\n\nmenuIconUnique: icon {{ "menu/unique", menuIconColor }};\nmenuIconShared: icon {{ "menu/shared", menuIconColor }};\n'
        lang = '"lng_unique_label" = "Unique";\n"lng_shared_label" = "Shared";\n'
        use = ('void Fill() {\n\tuse(st::menuIconUnique, tr::lng_unique_label(tr::now));\n'
               '\tuse(st::menuIconShared, tr::lng_shared_label(tr::now));\n}\n')
        other = 'void Other() {\n\tuse(st::menuIconShared, tr::lng_shared_label(tr::now));\n}\n'
        self.repo.write({
            src + 'ui/menu_icons.style': style,
            'Telegram/Resources/langs/lang.strings': lang,
            src + 'low/fill.cpp': use,
            src + 'app/other.cpp': other,
        })
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Styles.')
        self.repo.write({src + 'low/fill.cpp': use.replace(
            '\tuse(st::menuIconUnique, tr::lng_unique_label(tr::now));\n', '')})
        _, warnings = self.run_check()
        orphans = [w.split(':')[0] for w in warnings if 'last use' in w]
        self.assertEqual(sorted(orphans), ['lng_unique_label', 'menuIconUnique'], warnings)

    def test_removed_numeric_literals_keep_the_check_running(self):
        src = 'Telegram/SourceFiles/'
        constants = ('constexpr auto kEpsilon = 1e-4;\nconstexpr auto kMask = 0x1F;\n'
                     'constexpr auto kLimit = 10ull;\nconstexpr auto kHalf = 0.5f;\n\n')
        self.repo.write({src + 'low/low.cpp': LOW.replace(
            'namespace Low {\n\n', 'namespace Low {\n\n' + constants)})
        self.repo.git('commit', '-qam', 'Constants.')
        self.repo.write({src + 'low/low.cpp': LOW})
        self.assertEqual(self.run_check(), ([], []))

    def test_last_use_beside_a_numeric_literal_reports_orphan(self):
        src = 'Telegram/SourceFiles/'
        step = 'constexpr auto kBaseStep = 4;\n'
        scaled = 'constexpr auto kScaled = kBaseStep * 1e-4;\n'
        self.repo.write({src + 'low/low.cpp': LOW.replace(
            'namespace Low {\n\n', 'namespace Low {\n\n' + step + scaled + '\n')})
        self.repo.git('commit', '-qam', 'Scaled.')
        self.repo.write({src + 'low/low.cpp': LOW.replace(
            'namespace Low {\n\n', 'namespace Low {\n\n' + step + '\n')})
        errors, warnings = self.run_check()
        self.assertEqual(errors, [])
        self.assertEqual(len(warnings), 1, warnings)
        self.assertTrue(warnings[0].startswith('kBaseStep:'), warnings)
        self.assertIn('the change removed its last use; only its definition remains',
                      warnings[0], warnings)
        self.assertIn(src + 'low/low.cpp', warnings[0], warnings)

    def test_removed_style_definition_still_used_is_reported(self):
        src = 'Telegram/SourceFiles/'
        style = 'menuIconGone: icon {{ "menu/gone", menuIconColor }};\n'
        self.repo.write({
            src + 'ui/menu_icons.style': style,
            src + 'platform/win/menu_win.cpp': 'void Use() {\n\tuse(st::menuIconGone);\n}\n',
        })
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Style.')
        self.repo.write({src + 'ui/menu_icons.style': '\n'})
        _, warnings = self.run_check()
        self.assertTrue(any(w.startswith('menuIconGone:') and 'menu_win.cpp' in w for w in warnings), warnings)

    def test_complete_deletion_is_clean(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({
            src + 'app/app.cpp': APP.replace('Low::Twice(value)', 'value'),
            src + 'low/low.cpp': LOW.replace(
                'int Twice(int value) {\n\treturn value * 2;\n}\n\n', ''),
            src + 'low/low.h': '#pragma once\n',
        })
        self.assertEqual(self.run_check(), ([], []))

    def test_moved_definition_is_not_stranded(self):
        src = 'Telegram/SourceFiles/'
        self.repo.write({
            src + 'low/low.cpp': LOW.replace(
                'int Twice(int value) {\n\treturn value * 2;\n}\n\n', ''),
            src + 'low/twice.cpp': '#include "low/low.h"\n\nnamespace Low {\n\n'
                'int Twice(int value) {\n\treturn value * 2;\n}\n\n} // namespace Low\n',
        })
        _, warnings = self.run_check()
        self.assertFalse(any(w.startswith('Twice:') for w in warnings), warnings)

    def commit_panel(self):
        path = 'Telegram/SourceFiles/low/panel.cpp'
        self.repo.write({'.gitattributes': '* text=auto\n', path: PANEL}, newline='\n')
        self.assertNotIn(b'\r\n', (self.repo.root / path).read_bytes())
        self.repo.git('add', '-A')
        self.repo.git('commit', '-qm', 'Panel.')
        self.assertNotIn('\r\n', self.repo.git('show', 'HEAD:' + path))
        return path

    def test_crlf_tree_keeps_a_commented_definition(self):
        path = self.commit_panel()
        grown = PANEL.replace('} // namespace Low\n',
                              'int Unrelated() {\n\treturn 0;\n}\n\n} // namespace Low\n')
        self.repo.write({path: grown}, newline='\r\n')
        self.assertIn(b'\r\n', (self.repo.root / path).read_bytes())
        crlf = self.run_check()
        self.repo.write({path: grown}, newline='\n')
        self.assertNotIn(b'\r\n', (self.repo.root / path).read_bytes())
        lf = self.run_check()
        with self.subTest('CRLF keeps the definition'):
            self.assertFalse(any('definition removed' in w for w in crlf[1]), crlf[1])
        with self.subTest('CRLF equals LF'):
            self.assertEqual(crlf, lf)
        with self.subTest('LF is clean'):
            self.assertEqual(lf, ([], []))

    def test_crlf_tree_still_reports_a_removed_definition(self):
        path = self.commit_panel()
        definition = ('// keeps the width positive, as std::max(width, 1) does in callers\n'
                      'void Panel::finalizeLayout(int width) {\n\t_width = width;\n}\n\n')
        removed = PANEL.replace(definition, '')
        self.assertNotEqual(removed, PANEL)
        self.repo.write({path: removed}, newline='\r\n')
        self.assertIn(b'\r\n', (self.repo.root / path).read_bytes())
        crlf = self.run_check()
        self.repo.write({path: removed}, newline='\n')
        self.assertNotIn(b'\r\n', (self.repo.root / path).read_bytes())
        lf = self.run_check()
        errors, warnings = crlf
        self.assertEqual(errors, [])
        self.assertEqual(len(warnings), 1, warnings)
        self.assertTrue(warnings[0].startswith('finalizeLayout:'), warnings)
        self.assertIn('definition removed but still mentioned', warnings[0], warnings)
        self.assertEqual(crlf, lf)


class SubmoduleCheckTests(unittest.TestCase):
    """`health.py check` over a real `Telegram/lib_webrtc` submodule, run the
    way the review step runs it."""
    ROOT = 'Telegram/lib_webrtc'
    EXISTING = 'int Existing() {\n\treturn 1;\n}\n'
    BIG = ''.join(f'int Value{i}() {{\n\treturn {i};\n}}\n\n' for i in range(1100))
    NEW = ''.join(f'int Fresh{i}() {{\n\treturn {i} + 1;\n}}\n\n' for i in range(1100))

    def setUp(self):
        self.library = Repo({'webrtc/existing.cpp': self.EXISTING, 'webrtc/big.cpp': self.BIG})
        self.addCleanup(self.library.temp.cleanup)
        self.repo = Repo(fixture())
        self.addCleanup(self.repo.temp.cleanup)
        self.add_submodule(self.library, self.ROOT)
        self.repo.git('commit', '-qm', 'Library.')
        self.base = self.head()

    def add_submodule(self, library, root):
        self.repo.git('-c', 'protocol.file.allow=always', 'submodule', 'add', '-q',
                      str(library.root), root)
        self.repo.git('-C', root, 'config', 'user.name', 'Fixture')
        self.repo.git('-C', root, 'config', 'user.email', 'fixture@example.invalid')

    def commit_library(self, pin=True):
        """Commits the submodule's working tree; `pin` commits the moved pin too."""
        self.repo.git('-C', self.ROOT, 'add', '-A')
        self.repo.git('-C', self.ROOT, 'commit', '-qm', 'Change.')
        if pin:
            self.repo.git('add', self.ROOT)
            self.repo.git('commit', '-qm', 'Pin.')

    def head(self):
        return self.repo.git('rev-parse', 'HEAD').strip()

    def health(self, *args, repo=None):
        script = Path(__file__).resolve().parent / 'health.py'
        return subprocess.run(
            [sys.executable, str(script), '--repo', str(repo or self.repo.root), *args],
            capture_output=True, text=True)

    def check(self, *extra, base=None, repo=None):
        return self.health('check', '--base', base or self.base, *extra, repo=repo)

    def assert_report(self, result, code, errors=(), warnings=()):
        """`check` printed exactly these findings, nothing on stderr, and
        exited with `code`."""
        expected = ''.join(
            f'## {title}\n\n' + ''.join(f'- {item}\n' for item in items) + '\n'
            for title, items in (('Errors', errors), ('Warnings', warnings)) if items)
        self.assertEqual((result.returncode, result.stderr, result.stdout),
                         (code, '', expected or 'Code health check: clean.\n'))

    def new_file(self, path):
        return f'{path}: new file starts at 4401 lines (limit 4000).'

    def gap(self, reason):
        return f'{self.ROOT}: changed, but not read: {reason}.'

    def test_committed_pin_move_is_checked(self):
        new = self.ROOT + '/webrtc/new.cpp'
        self.repo.write({new: self.NEW})
        self.commit_library()
        self.assertEqual(self.repo.git('diff', '--name-status', self.base, '--', 'Telegram'),
                         f'M\t{self.ROOT}\n')
        self.assert_report(self.check(), 1, errors=[self.new_file(new)])

    def test_dirty_submodule_working_tree_is_checked(self):
        new = self.ROOT + '/webrtc/new.cpp'
        self.repo.write({new: self.NEW})
        with self.subTest('untracked'):
            self.assert_report(self.check(base='HEAD'), 1, errors=[self.new_file(new)])
        self.repo.git('-C', self.ROOT, 'add', '-A')
        with self.subTest('in the submodule index'):
            self.assert_report(self.check(base='HEAD'), 1, errors=[self.new_file(new)])
        self.commit_library(pin=False)
        with self.subTest('committed in the submodule only'):
            self.assert_report(self.check(base='HEAD'), 1, errors=[self.new_file(new)])
        self.assertEqual(self.head(), self.base)

    def test_existing_submodule_file_is_measured_against_its_pin(self):
        big = self.ROOT + '/webrtc/big.cpp'
        self.repo.write({big: self.BIG + 'int Extra() {\n\treturn 0;\n}\n'})
        with self.subTest('three lines'):
            self.assert_report(self.check(), 0)
        more = ''.join(f'int More{i}() {{\n\treturn {i};\n}}\n' for i in range(10))
        self.repo.write({big: self.BIG + more})
        grows = (f'{big}: grows 4401 -> 4431 lines while over the 4000-line limit; '
                 f'put the new code in a new file.')
        with self.subTest('dirty'):
            self.assert_report(self.check(), 0, warnings=[grows])
        self.commit_library()
        with self.subTest('committed'):
            self.assert_report(self.check(), 0, warnings=[grows])
        with self.subTest('strict'):
            self.assert_report(self.check('--strict'), 1, errors=[grows])

    def test_missing_base_pin_is_named(self):
        missing = 'a' * 40
        self.repo.git('update-index', '--cacheinfo', f'160000,{missing},{self.ROOT}')
        self.repo.git('commit', '-qm', 'Unknown pin.')
        self.repo.git('add', self.ROOT)
        gap = self.gap(f'its base pin {missing[:10]} is unavailable locally')
        with self.subTest('default'):
            self.assert_report(self.check(base='HEAD'), 0, warnings=[gap])
        with self.subTest('strict'):
            self.assert_report(self.check('--strict', base='HEAD'), 0, warnings=[gap])
        big = 'Telegram/SourceFiles/app/big.cpp'
        self.repo.write({big: self.NEW})
        with self.subTest('beside a superproject error'):
            self.assert_report(self.check(base='HEAD'), 1,
                               errors=[self.new_file(big)], warnings=[gap])

    def test_repo_on_a_submodule_refuses_in_one_line(self):
        checkout = self.repo.root / self.ROOT
        result = self.check(base='HEAD', repo=checkout)
        self.assertEqual((result.returncode, result.stdout), (2, ''))
        self.assertEqual(result.stderr, (
            f'{checkout} has no Telegram folder; run check from the superproject, '
            'which reads changed Telegram/lib_* submodules itself.\n'))

    def test_superproject_change_beside_a_submodule_is_unchanged(self):
        with self.subTest('no change'):
            self.assert_report(self.check(base='HEAD'), 0)
        big = 'Telegram/SourceFiles/app/big.cpp'
        self.repo.write({big: self.NEW})
        with self.subTest('superproject new file'):
            self.assert_report(self.check(base='HEAD'), 1, errors=[self.new_file(big)])

    def test_unavailable_checkout_is_skipped_or_named(self):
        self.repo.write({self.ROOT + '/webrtc/new.cpp': self.NEW})
        self.commit_library()
        self.repo.git('submodule', 'deinit', '-f', self.ROOT)
        gap = self.gap('it has no checkout here')
        with self.subTest('unchanged pin'):
            self.assert_report(self.check(base='HEAD'), 0)
        with self.subTest('moved pin'):
            self.assert_report(self.check(), 0, warnings=[gap])
        moved = self.head()
        self.repo.git('rm', '-q', self.ROOT)
        self.repo.git('commit', '-qm', 'Remove.')
        with self.subTest('removed'):
            self.assert_report(self.check(base=moved), 0, warnings=[gap])

    def test_added_submodule_files_are_new(self):
        library = Repo({'n.cpp': self.NEW})
        self.addCleanup(library.temp.cleanup)
        self.add_submodule(library, 'Telegram/lib_new')
        new = 'Telegram/lib_new/n.cpp'
        with self.subTest('registration staged'):
            self.assert_report(self.check(), 1, errors=[self.new_file(new)])
        self.repo.git('commit', '-qm', 'New library.')
        with self.subTest('registration committed'):
            self.assert_report(self.check(), 1, errors=[self.new_file(new)])

    def test_staged_check_names_a_moved_pin(self):
        self.repo.write({self.ROOT + '/webrtc/new.cpp': self.NEW})
        with self.subTest('library change outside the index'):
            self.assert_report(self.check('--staged', base='HEAD'), 0)
        self.commit_library(pin=False)
        self.repo.git('add', self.ROOT)
        with self.subTest('staged pin'):
            self.assert_report(self.check('--staged', base='HEAD'), 0, warnings=[
                self.gap('--staged sees only its pin; check without --staged')])

    def test_repeated_code_in_a_submodule_is_reported(self):
        body = ''.join(f'\tauto value{i} = compute({i}, other{i});\n' for i in range(12))
        existing = self.ROOT + '/webrtc/existing.cpp'
        first = self.EXISTING + 'void A() {\n' + body + '}\n'
        self.repo.write({existing: first})
        self.commit_library()
        self.repo.write({existing: first + '\nvoid C() {\n' + body + '}\n'})
        self.assert_report(self.check(base='HEAD'), 0, warnings=[
            f'{existing}:20-31: repeats 12 lines of {existing}:5; reuse or promote it instead.'])

    def test_removed_submodule_definition_still_mentioned_is_reported(self):
        user = 'Telegram/SourceFiles/app/user.cpp'
        self.repo.write({user: 'void Use() {\n\tExisting();\n}\n'})
        self.repo.git('add', user)
        self.repo.git('commit', '-qm', 'User.')
        base = self.head()
        self.repo.remove(self.ROOT + '/webrtc/existing.cpp')
        self.commit_library()
        self.assert_report(self.check(base=base), 0, warnings=[
            f'Existing: definition removed but still mentioned at {user}:2; remove what '
            f'is left, or keep it if code this host does not compile calls it.'])

    def test_removed_last_use_in_a_submodule_reports_orphan(self):
        existing = self.ROOT + '/webrtc/existing.cpp'
        helper = 'int Helper(int value) {\n\treturn value + 1;\n}\n\n'
        pick = ('int Pick(bool flag, int value) {\n\treturn flag\n'
                '\t\t? value\n\t\t: Helper(value);\n}\n')
        self.repo.write({existing: self.EXISTING + '\n' + helper + pick})
        self.commit_library()
        self.repo.write({existing: self.EXISTING + '\n' + helper
                         + pick.replace(': Helper(value);', ': value + 1;')})
        self.assert_report(self.check(base='HEAD'), 0, warnings=[
            f'Helper: the change removed its last use; only its definition remains at '
            f'{existing}:5; remove it too.'])

    def test_plain_lib_folder_stays_in_the_superproject(self):
        kept = 'Telegram/lib_plain/kept.cpp'
        fresh = 'Telegram/lib_plain/fresh.cpp'
        self.repo.write({kept: self.BIG})
        self.repo.git('add', kept)
        self.repo.git('commit', '-qm', 'Plain folder.')
        self.repo.write({kept: self.BIG + 'int Extra() {\n\treturn 0;\n}\n', fresh: self.NEW})
        self.assert_report(self.check(base='HEAD'), 1, errors=[self.new_file(fresh)])

    def test_moves_still_reads_only_the_superproject(self):
        self.repo.write({self.ROOT + '/webrtc/new.cpp': self.NEW})
        with self.subTest('untracked in the submodule'):
            result = self.health('moves', '--base', 'HEAD')
            self.assertEqual((result.returncode, result.stderr, result.stdout), (
                0, '', 'Moved lines: 0\nAdded declarations: 0\nVerdict: MOVE_ONLY\n'))
        old = self.repo.git('rev-parse', f'HEAD:{self.ROOT}').strip()
        self.commit_library()
        new = self.repo.git('rev-parse', f'HEAD:{self.ROOT}').strip()
        with self.subTest('committed pin'):
            result = self.health('moves', '--base', self.base)
            self.assertEqual((result.returncode, result.stderr, result.stdout), (
                1, '', 'Moved lines: 0\nAdded declarations: 0\nVerdict: NOT_MOVE_ONLY\n'
                f'\n## Added lines that were not moved\n\n- 1x Subproject commit {new}\n'
                f'\n## Removed lines that did not reappear\n\n- 1x Subproject commit {old}\n'))


class VerifyTests(unittest.TestCase):
    def test_deleted_candidate_is_resolved(self):
        repo = Repo(fixture())
        self.addCleanup(repo.temp.cleanup)
        script = Path(__file__).resolve().parent / 'health.py'
        identity = 'unused:Telegram/SourceFiles/app/app.cpp:Run'

        def verify():
            return subprocess.run(
                [sys.executable, str(script), '--repo', str(repo.root), 'verify', identity],
                capture_output=True, text=True)

        before = verify()
        self.assertEqual(before.returncode, 1)
        self.assertIn('present', before.stdout)
        repo.write({'Telegram/SourceFiles/app/app.cpp': APP.replace(
            'int Run(\n\t\tint value) {\n\treturn Low::Twice(value);\n}\n\n', '')})
        after = verify()
        self.assertEqual(after.returncode, 0, after.stdout + after.stderr)
        self.assertIn('resolved', after.stdout)
        typo = subprocess.run(
            [sys.executable, str(script), '--repo', str(repo.root), 'verify', 'clone:000000000000'],
            capture_output=True, text=True)
        self.assertEqual(typo.returncode, 2)
        self.assertIn('unknown', typo.stdout)


class AtlasTests(unittest.TestCase):
    TEXT = dedent("""
        # Source atlas

        ## Model

        ### low — Low-level helpers
        - Paths: `SourceFiles/low/`
        - Owns arithmetic.

        ### app — Application
        - Paths: `SourceFiles/app/`, `SourceFiles/low/special_*`, `SourceFiles/low/low.h`
        - Owns the entry point.
    """)

    def test_most_specific_pattern_wins(self):
        parsed = atlas.Atlas(self.TEXT)
        self.assertEqual(parsed.area_of('Telegram/SourceFiles/low/low.cpp'), 'low')
        self.assertEqual(parsed.area_of('Telegram/SourceFiles/low/special_case.cpp'), 'app')
        self.assertEqual(parsed.area_of('Telegram/SourceFiles/app/app.cpp'), 'app')
        self.assertIsNone(parsed.area_of('Telegram/SourceFiles/other/x.cpp'))

    def test_check_reports_unmapped_and_unused(self):
        repo = Repo(dict(fixture(), **{
            'Telegram/SourceFiles/other/other.cpp': 'void Other() {\n}\n',
        }))
        self.addCleanup(repo.temp.cleanup)
        tree = sources.from_worktree(repo.root)
        result = atlas.check(atlas.Atlas(self.TEXT), tree)
        self.assertEqual(result['unmapped'], ['Telegram/SourceFiles/other/other.cpp'])
        self.assertEqual(result['unused'], [('app', 'SourceFiles/low/special_*')])

    def test_scan_names_areas_by_the_atlas(self):
        repo = Repo(dict(fixture(), **{atlas.ATLAS_PATH: self.TEXT}))
        self.addCleanup(repo.temp.cleanup)
        snap = report.snapshot(sources.from_worktree(repo.root))
        self.assertEqual(snap['files']['Telegram/SourceFiles/low/low.cpp']['area'], 'low')
        self.assertEqual(snap['files']['Telegram/SourceFiles/low/low.h']['area'], 'app')
        found = report.findings(snap)
        self.assertIn('stale-atlas:app:SourceFiles/low/special_*', found)
        self.assertNotIn(f'stale-map:{atlas.ATLAS_PATH}', found)

    def test_large_directories_split_into_large_subdirectories(self):
        files = {
            'Telegram/SourceFiles/big/a.cpp': 20000,
            'Telegram/SourceFiles/big/sub/b.cpp': 15000,
            'Telegram/SourceFiles/big/tiny/c.cpp': 500,
            'Telegram/SourceFiles/small/d.cpp': 1000,
        }
        folders, _ = atlas.candidates(files)
        self.assertEqual(folders, {
            'Telegram/SourceFiles',
            'Telegram/SourceFiles/big',
            'Telegram/SourceFiles/big/sub',
            'Telegram/SourceFiles/small',
        })
        self.assertEqual(atlas.owner('Telegram/SourceFiles/big/tiny/c.cpp', folders),
                         'Telegram/SourceFiles/big')


class StateTests(unittest.TestCase):
    def setUp(self):
        self.repo = Repo(fixture())
        self.addCleanup(self.repo.temp.cleanup)
        queue = tempfile.TemporaryDirectory()
        self.addCleanup(queue.cleanup)
        self.queue = Path(queue.name)
        self.published = self.queue / 'code-health'
        self.state = self.queue / 'worktree' / 'code-health'
        self.commit = self.repo.git('rev-parse', 'HEAD').strip()

    def run_health(self, handler, **values):
        args = dict(repo=str(self.repo.root), queue=str(self.queue), ref='HEAD',
                    fetch=False, state=None, force=False)
        args.update(values)
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = handler(SimpleNamespace(**args))
        return code, output.getvalue()

    def test_default_scan_refreshes_private_alpha_and_fails_if_fetch_fails(self):
        upstream = Repo(fixture())
        self.addCleanup(upstream.temp.cleanup)
        upstream.git('switch', '-c', 'alpha')
        self.repo.git('remote', 'add', 'private', str(upstream.root))
        self.repo.git('fetch', 'private')
        self.repo.git('branch', 'private/alpha', 'HEAD')
        upstream.git('commit', '--allow-empty', '-m', 'Advance alpha.')
        tip = upstream.git('rev-parse', 'HEAD').strip()
        cmd = [sys.executable, health.__file__, '--repo', str(self.repo.root),
               'scan', '--queue', str(self.queue), '--state', str(self.state)]
        result = json.loads(subprocess.check_output(cmd, text=True))
        self.assertEqual((result['ref'], result['commit']), ('private/alpha', tip))
        self.assertEqual(self.repo.git('rev-parse', 'HEAD').strip(), self.commit)
        ledger = self.state / 'ledger.json'
        recorded = ledger.read_bytes()
        upstream.git('branch', '-m', 'retired')
        failed = subprocess.run(cmd + ['--force'], capture_output=True)
        self.assertNotEqual(failed.returncode, 0)
        self.assertEqual(ledger.read_bytes(), recorded)

    def test_published_commit_recovery_uses_the_recorded_branch(self):
        upstream = Repo(fixture())
        self.addCleanup(upstream.temp.cleanup)
        upstream.git('commit', '--allow-empty', '-m', 'Historical scan.')
        commit = upstream.git('rev-parse', 'HEAD').strip()
        self.repo.git('remote', 'add', 'origin', str(upstream.root))
        health.ensure_commit(self.repo.root, {'ref': 'origin/dev', 'commit': commit})
        self.assertEqual(self.repo.git('rev-parse', 'origin/dev').strip(), commit)

    def test_recorded_scan_writes_state_once_a_day(self):
        _, output = self.run_health(health.command_scan, state=str(self.state))
        self.assertEqual(json.loads(output)['ledger'], str(self.state / 'ledger.json'))
        ledger = json.loads((self.state / 'ledger.json').read_text(encoding='utf-8'))
        self.assertEqual(ledger['commit'], self.commit)
        self.assertTrue((self.state / ledger['run'] / 'report.md').is_file())
        self.assertTrue((self.state / ledger['run'] / 'harness.md').is_file())
        harness_data = json.loads((self.state / ledger['run'] / 'harness.json').read_text())
        self.assertEqual(harness_data['commit'], self.commit)
        self.assertFalse(harness_data['coverage']['available'])
        self.assertTrue((self.published / '.local' / 'snapshots'
                         / f'{self.commit}.json').is_file())
        _, output = self.run_health(health.command_scan, state=str(self.state))
        self.assertIn('skipped', json.loads(output))
        self.run_health(health.command_scan, state=str(self.state), force=True)
        history = (self.state / 'history.jsonl').read_text(encoding='utf-8')
        self.assertEqual(len(history.splitlines()), 2)
        self.assertEqual(json.loads(history.splitlines()[0])['ref'], 'HEAD')

    def test_working_tree_scan_leaves_the_ledger_alone(self):
        _, output = self.run_health(health.command_scan, ref=None)
        result = json.loads(output)
        self.assertIsNone(result['ledger'])
        self.assertTrue(Path(result['run_directory'], 'report.md').is_file())
        self.assertFalse(self.published.exists())
        code, _ = self.run_health(health.command_scan, ref=None, state=str(self.state))
        self.assertEqual(code, 2)
        self.assertFalse(self.state.exists())

    def test_area_rebuilds_a_missing_snapshot_of_the_published_scan(self):
        self.run_health(health.command_scan, state=str(self.published))
        (self.published / '.local' / 'snapshots' / f'{self.commit}.json').unlink()
        code, output = self.run_health(health.command_area, area='low')
        self.assertEqual(code, 0)
        self.assertIn('Telegram/SourceFiles/low/low.cpp', output)

    def test_source_worktree_is_created_reused_and_removed(self):
        _, output = self.run_health(health.command_worktree, remove=None)
        path = Path(json.loads(output)['path'])
        self.addCleanup(lambda: path.exists() and self.run_health(
            health.command_worktree, remove=str(path)))
        self.assertEqual(self.repo.git('-C', str(path), 'rev-parse', 'HEAD').strip(),
                         self.commit)
        _, again = self.run_health(health.command_worktree, remove=None)
        self.assertEqual(Path(json.loads(again)['path']), path)
        code, _ = self.run_health(health.command_worktree, remove=str(self.queue))
        self.assertEqual(code, 1)
        self.run_health(health.command_worktree, remove=str(path))
        self.assertFalse(path.exists())


class MoveTests(unittest.TestCase):
    def test_extracting_a_function_into_a_new_file_is_move_only(self):
        repo = Repo(fixture())
        self.addCleanup(repo.temp.cleanup)
        repo.write({
            'Telegram/SourceFiles/app/app.cpp': APP.replace(
                '#include "low/low.h"\n', '#include "low/low.h"\n#include "app/run.h"\n').replace(
                'int Run(\n\t\tint value) {\n\treturn Low::Twice(value);\n}\n\n', ''),
            'Telegram/SourceFiles/app/run.h': '#pragma once\n\nnamespace App {\n\nint Run(\n\t\tint value);\n\n} // namespace App\n',
            'Telegram/SourceFiles/app/run.cpp': '#include "app/run.h"\n\nnamespace App {\n\nint Run(\n\t\tint value) {\n\treturn Low::Twice(value);\n}\n\n} // namespace App\n',
        })
        repo.git('add', '-A')
        result = review.moves(repo.root, 'HEAD', staged=True)
        self.assertTrue(result['move_only'], result)

    def test_move_into_untracked_file_is_move_only(self):
        repo = Repo(fixture())
        self.addCleanup(repo.temp.cleanup)
        repo.write({
            'Telegram/SourceFiles/app/app.cpp': APP.replace(
                'int Run(\n\t\tint value) {\n\treturn Low::Twice(value);\n}\n\n', ''),
            'Telegram/SourceFiles/app/run.cpp': '#include "low/low.h"\n\nnamespace App {\n\nint Run(\n\t\tint value) {\n\treturn Low::Twice(value);\n}\n\n} // namespace App\n',
        })
        result = review.moves(repo.root, 'HEAD')
        self.assertTrue(result['move_only'], result)

    def test_changed_initializer_value_is_not_move_only(self):
        body = 'auto Make() {\n\treturn Options{\n\t\t.limit = 100,\n\t\t.name = u"a"_q,\n\t};\n}\n'
        repo = Repo(dict(fixture(), **{'Telegram/SourceFiles/low/make.cpp': body}))
        self.addCleanup(repo.temp.cleanup)
        repo.remove('Telegram/SourceFiles/low/make.cpp')
        repo.write({'Telegram/SourceFiles/app/make.cpp': body.replace('100', '5000')})
        result = review.moves(repo.root, 'HEAD')
        self.assertFalse(result['move_only'], result)

    def test_reordered_statements_are_not_move_only(self):
        body = 'void Run() {\n\tfirst();\n\tsecond();\n\tthird();\n}\n'
        repo = Repo(dict(fixture(), **{'Telegram/SourceFiles/low/run.cpp': body}))
        self.addCleanup(repo.temp.cleanup)
        repo.remove('Telegram/SourceFiles/low/run.cpp')
        repo.write({'Telegram/SourceFiles/app/run.cpp': body.replace(
            '\tfirst();\n\tsecond();', '\tsecond();\n\tfirst();')})
        result = review.moves(repo.root, 'HEAD')
        self.assertFalse(result['move_only'], result)

    def test_reordered_functions_are_move_only(self):
        one = 'void One() {\n\tfirst();\n}\n\n'
        two = 'void Two() {\n\tsecond();\n}\n'
        repo = Repo(dict(fixture(), **{'Telegram/SourceFiles/low/run.cpp': one + two}))
        self.addCleanup(repo.temp.cleanup)
        repo.remove('Telegram/SourceFiles/low/run.cpp')
        repo.write({'Telegram/SourceFiles/app/run.cpp': two + '\n' + one})
        result = review.moves(repo.root, 'HEAD')
        self.assertTrue(result['move_only'], result)

    def test_changed_logic_is_not_move_only(self):
        repo = Repo(fixture())
        self.addCleanup(repo.temp.cleanup)
        repo.write({'Telegram/SourceFiles/low/low.cpp': LOW.replace('value * 2', 'value * 3')})
        result = review.moves(repo.root, 'HEAD')
        self.assertFalse(result['move_only'])
        self.assertEqual(result['lost'], [('return value * 2;', 1)])


if __name__ == '__main__':
    unittest.main()
