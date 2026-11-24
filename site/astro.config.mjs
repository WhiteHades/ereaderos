import { defineConfig } from 'astro/config';
import starlight from '@astrojs/starlight';

// SITE_URL is set where the site is built for the public; nothing here names the address.
export default defineConfig({
  site: process.env.SITE_URL ?? 'http://localhost:4321',
  integrations: [
    starlight({
      title: 'ereaderOS',
      description: 'A quiet, fast, open reading system for e-readers.',
      favicon: '/favicon.svg',
      customCss: ['./src/styles/tokens.css', './src/styles/site.css'],
      components: { Head: './src/components/Head.astro', Footer: './src/components/Footer.astro' },
      head: [
        { tag: 'meta', attrs: { name: 'theme-color', media: '(prefers-color-scheme: light)', content: '#fbfbfa' } },
        { tag: 'meta', attrs: { name: 'theme-color', media: '(prefers-color-scheme: dark)', content: '#151515' } },
      ],
      sidebar: [
        { label: 'Start', items: ['start/devices', 'start/install', 'start/first-steps', 'start/go-back', 'start/troubleshooting'] },
        { label: 'Use', items: ['use/reading', 'use/library', 'use/add-books', 'use/wifi', 'use/display', 'use/sleep', 'use/updates'] },
        { label: 'Your device', items: ['owner/apps', 'owner/access', 'owner/keys'] },
        { label: 'Contribute', items: ['contribute/add-a-device', 'contribute/build', 'contribute/how-it-works'] },
        { label: 'Project', items: ['project/status', 'project/privacy', 'project/legal', 'project/press'] },
      ],
    }),
  ],
});
