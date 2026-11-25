import { defineConfig } from 'astro/config';
import starlight from '@astrojs/starlight';

export default defineConfig({
  site: 'https://ereaderos.org',
  // Styles travel inside each page: one request fewer, and no page can lose them while a new version rolls out.
  build: { inlineStylesheets: 'always' },
  integrations: [
    starlight({
      title: 'ereaderOS',
      description: 'A small and fast, open operating system for e-readers, powered by Linux, that starts on your books, runs your apps, and answers to nobody else.',
      favicon: '/favicon.svg',
      logo: { light: './src/assets/logo-light.svg', dark: './src/assets/logo-dark.svg', alt: '' },
      customCss: ['./src/styles/tokens.css', './src/styles/site.css'],
      components: { Head: './src/components/Head.astro', Header: './src/components/Header.astro', Footer: './src/components/Footer.astro', Hero: './src/components/Nothing.astro', Search: './src/components/Nothing.astro' },
      // No search: the site is small, its sidebar names every page, and it saves the index and its WebAssembly.
      pagefind: false,
      expressiveCode: { emitExternalStylesheet: false },
      head: [
        { tag: 'meta', attrs: { name: 'theme-color', media: '(prefers-color-scheme: light)', content: '#fbfbfa' } },
        { tag: 'meta', attrs: { name: 'theme-color', media: '(prefers-color-scheme: dark)', content: '#151515' } },
      ],
      sidebar: [
        { label: 'Start', items: ['start/devices', 'start/install', 'start/first-steps', 'start/go-back', 'start/troubleshooting'] },
        { label: 'Use', items: ['use/reading', 'use/library', 'use/add-books', 'use/wifi', 'use/display', 'use/sleep', 'use/updates'] },
        { label: 'Your device', items: ['owner/apps', 'owner/access', 'owner/keys'] },
        { label: 'Contribute', items: ['contribute/help', 'contribute/add-a-device', 'contribute/build', 'contribute/how-it-works'] },
        { label: 'Project', items: ['project/status', 'project/privacy', 'project/legal', 'project/press'] },
      ],
    }),
  ],
});
